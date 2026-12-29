// LC-86 (#6183): placed and pre-built land structures reveal fog from their own rows. The sensor rows come from
// land_static_sensor_table; the pad gates (pad_build_allowed and the fog cells they read) stay as they are.
// Synthetic content on a plain field; the stock-map witness is in land_start_tests (installed).
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/skirmish/land_fog.hpp"
#include "eawr/skirmish/land_start.hpp"
#include "land_test_support.hpp"
#include "../support/reverse_partition_executor.hpp"

#include <algorithm>
#include <iostream>
#include <map>

namespace {
using namespace eawr;
using namespace sim::tactical;
using namespace land_test;
using Bytes = std::vector<std::uint8_t>;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template <class T> T take(core::Result<T> result) {
    if (!result) throw std::runtime_error(result.error().message);
    return std::move(result).value();
}

template <class T> void must(core::Result<T> result) { if (!result) throw std::runtime_error(result.error().message); }
constexpr TypeId company_type = 11, member_type = 12;
const TypeId hq_type = skirmish::type_id("synthetic-hq");
const TypeId pad_type = skirmish::type_id("synthetic-pad");
const TypeId site_type = skirmish::type_id("synthetic-site");
const TypeId turret_type = skirmish::type_id("synthetic-turret");

units::LandStaticObject structure_row(const std::string& id, const bool reveal, const std::optional<Fixed> range) {
    units::LandStaticObject row;
    row.id = id; row.fog.reveal = reveal; row.fog.range = range;
    return row;
}

// The sensor rows of the placed statics: range, floor input, mod value, census-only and sampling-only rows, ordering.
void sensor_rows() {
    auto hq = structure_row("synthetic-hq", true, whole(300));
    hq.fog.dense_multiplier = Fixed::from_ratio(1, 4).value();
    hq.fog.multisample = true; hq.fog.box_x_offset = whole(3); hq.fog.box_y_offset = whole(-2);
    hq.fog.custom_hard_x = whole(12); hq.fog.custom_hard_y = whole(8);
    hq.scale_factor = whole(2);
    const auto bare = structure_row("synthetic-bare", true, {});                       // REVEAL without a range
    auto sampler = structure_row("synthetic-sampler", false, whole(200)); sampler.fog.multisample = true;
    auto silent = structure_row("synthetic-silent", false, whole(200));
    silent.hide_when_fogged = true;
    const auto mod = structure_row("synthetic-mod", true, whole(450));
    const auto census = structure_row("synthetic-census", true, whole(300));           // never a session object
    // An obstacle with a model and no authored hard extents (every stock multisample structure): the box is the model's.
    auto boxed = structure_row("synthetic-boxed", false, {}); boxed.fog.multisample = true;
    boxed.collision_half_x = whole(10); boxed.collision_half_y = whole(6); boxed.scale_factor = whole(2);
    // One authored hard extent overrides only its own axis, as for a unit.
    auto mixed = structure_row("synthetic-mixed", false, {}); mixed.fog.multisample = true;
    mixed.collision_half_x = whole(10); mixed.collision_half_y = whole(6); mixed.fog.custom_hard_x = whole(15);
    const std::vector rows{hq, bare, sampler, silent, mod, census, boxed, mixed};
    const std::vector<TypeId> session{skirmish::type_id("synthetic-mod"), skirmish::type_id("synthetic-hq"),
        skirmish::type_id("synthetic-silent"), skirmish::type_id("synthetic-bare"), skirmish::type_id("synthetic-sampler"),
        skirmish::type_id("synthetic-boxed"), skirmish::type_id("synthetic-mixed")};
    const auto table = skirmish::land_static_sensor_table(rows, session);
    const auto find = [&](const std::string_view id) -> const SensorProfile* {
        const auto type = skirmish::type_id(id);
        const auto found = std::find_if(table.begin(), table.end(), [&](const auto& row) { return row.type_id == type; });
        return found == table.end() ? nullptr : &*found;
    };
    const auto* hq_row = find("synthetic-hq");
    expect(hq_row && hq_row->reveals && hq_row->reveal_range == whole(300) && hq_row->multisample
            && hq_row->dense_multiplier == Fixed::from_ratio(1, 4).value() && hq_row->box_offset.x == whole(6)
            && hq_row->box_offset.y == whole(-4) && hq_row->half_extents.x == whole(24) && hq_row->half_extents.y == whole(16),
        "LC-86: a placed structure reveals its authored range; its fog box follows the authored extents and offsets, both scaled");
    const auto* bare_row = find("synthetic-bare");
    expect(bare_row && bare_row->reveals && bare_row->reveal_range == Fixed{},
        "LC-86: a REVEAL structure without a range reveals with range 0 (the sensor floors it)");
    const auto* sampler_row = find("synthetic-sampler");
    expect(sampler_row && !sampler_row->reveals && sampler_row->multisample && sampler_row->reveal_range == Fixed{},
        "LC-86: a structure that only samples the fog gets a row that does not reveal");
    expect(sampler_row && sampler_row->half_extents.x == Fixed{} && sampler_row->half_extents.y == Fixed{},
        "LC-89: a sampling structure with neither a model nor hard extents has no fog box");
    const auto* boxed_row = find("synthetic-boxed");
    expect(boxed_row && boxed_row->multisample && boxed_row->half_extents.x == whole(20) && boxed_row->half_extents.y == whole(12),
        "LC-89: without authored hard extents the fog box is the model's collision half extents times the scale");
    const auto* mixed_row = find("synthetic-mixed");
    expect(mixed_row && mixed_row->half_extents.x == whole(15) && mixed_row->half_extents.y == whole(6),
        "LC-89: an authored hard extent replaces only its own axis of the model box");
    const auto* hidden = find("synthetic-silent");
    expect(hidden && hidden->hide_when_fogged && !hidden->reveals,
        "a fog-bound marker publishes its hide flag without becoming a revealer");
    const auto* mod_row = find("synthetic-mod");
    expect(mod_row && mod_row->reveal_range == whole(450), "LC-86: a mod-authored range is used as authored");
    expect(!find("synthetic-census"), "LC-86: a census-only type (not a session object) gets no row");
    expect(table.size() == 7 && std::is_sorted(table.begin(), table.end(),
            [](const auto& a, const auto& b) { return a.type_id < b.type_id; })
        && std::adjacent_find(table.begin(), table.end(), [](const auto& a, const auto& b) { return a.type_id == b.type_id; }) == table.end(),
        "LC-86: the static sensor rows are strictly ascending by type id");
}

struct Layout {
    std::int64_t hq_x{410}, hq_y{190};
    std::int64_t pad_x{310}, pad_y{190};
    bool hq_reveals{true}, pad_reveals{false};
    std::int64_t hq_range{300}, pad_range{100};
    bool static_sensors{true};   // false = the table main has before this change: static types have no sensor row
};

struct Scene { TacticalSetup setup; TacticalContent content; };

// Player 1's base: a headquarters, a build pad and a company far from both (it reveals nothing: its type has no sensor row,
// so only the structure rows can reveal). Player 2 has one company far away.
Scene make_scene(const std::shared_ptr<const LandTerrain>& terrain, const Layout& layout) {
    Scene result;
    auto& content = result.content;
    content.domain = BattleDomain::land; content.land_terrain = terrain;
    content.land.clear_bit = clear;
    content.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    LandCompanyBinding binding;
    binding.type = company_type; binding.company.id = "synthetic-company";
    binding.company.team_max_speed = whole(60); binding.company.max_squad_size = 1;
    binding.company.team_collision_class = units::LandCollisionGroup::infantry;
    binding.effective_team_max_speed = whole(60);
    binding.formation_spacing = Fixed::from_ratio(1, 5).value();
    units::LandCompanyMember member;
    member.type = "synthetic-member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "walker"; member.max_speed = whole(80);
    member.locomotor = "synthetic-walking";
    binding.company.members.push_back(member);
    binding.members.push_back({member_type, {whole(80), whole(120), whole(150), whole(2), whole(1), false,
        units::LandCollisionGroup::infantry}, 0, {}, {}, {}});
    content.land.companies.push_back(std::move(binding));
    content.fog = take(skirmish::land_fog_rules(terrain->width(), terrain->height(), terrain->spacing(), whole(15), whole(6)));
    auto& setup = result.setup;
    setup.domain = BattleDomain::land; setup.seed = 49; setup.content_identity[0] = 7;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}, {3, 3, 3, 0}};
    const auto place = [&](sim::EntityId id, TypeId type, PlayerId owner, std::int64_t x, std::int64_t y, bool structure) {
        UnitState unit; unit.entity_id = id; unit.type_id = type; unit.owner = owner;
        unit.position = {whole(x), whole(y), {}};
        setup.units.push_back(unit);
        if (!structure) return;
        content.land.static_objects.push_back(type);
        LandOccupation occupation; occupation.object = id; occupation.primary_passability = wall;
        const auto column = static_cast<std::uint32_t>(x / 20), row = static_cast<std::uint32_t>(y / 20);
        for (std::uint32_t cy = row - 1; cy <= row + 1; ++cy) for (std::uint32_t cx = column - 1; cx <= column + 1; ++cx)
            occupation.primary_cells.push_back(cy * terrain->width() + cx);
        content.land.occupations.push_back(std::move(occupation));
    };
    place(1, company_type, 1, 150, 600, false);
    place(2, company_type, 2, 1100, 700, false);
    place(3, hq_type, 1, layout.hq_x, layout.hq_y, true);
    place(4, pad_type, 1, layout.pad_x, layout.pad_y, true);
    // The pad economy of the land economy tests: a pad profile, its menu, the construction site and its child.
    for (const TypeId type : {pad_type, hq_type, site_type, turret_type}) {
        DurabilityProfile health; health.type_id = type; health.max_hull = whole(300);
        content.durability.profiles.push_back(health);
    }
    auto& economy = content.economy;
    economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    StationMenu pad_menu; pad_menu.station = pad_type; pad_menu.faction = 1; pad_menu.station_producer = false;
    pad_menu.options = {{site_type, BuildKind::structure, BuildQueue::units, whole(100), 30, 30, 0, true}};
    economy.menus = {pad_menu};
    economy.pads.neutral = 3;
    economy.pads.capture = {{pad_type, whole(100), whole(5), {1, 2}, false, true, true}};
    economy.pads.construction = {{site_type, turret_type, whole(100), 1, 1}};
    economy.pads.influence = {{pad_type, false}, {site_type, false}, {turret_type, false}};
    // The rows are strictly ascending by type id; the synthetic ids are hashes of their names.
    std::sort(economy.pads.influence.begin(), economy.pads.influence.end(), [](const auto& left, const auto& right) { return left.type < right.type; });
    std::sort(content.durability.profiles.begin(), content.durability.profiles.end(),
        [](const auto& left, const auto& right) { return left.type_id < right.type_id; });
    // The sensor rows: what the structures' own REVEAL rows give them (or nothing, as before this change).
    if (layout.static_sensors) {
        const std::vector rows{structure_row("synthetic-hq", layout.hq_reveals, whole(layout.hq_range)),
            structure_row("synthetic-pad", layout.pad_reveals, whole(layout.pad_range))};
        content.sensors = skirmish::land_static_sensor_table(rows, content.land.static_objects);
    }
    return result;
}

struct Gate { bool allowed{}, revealed_owner{}, revealed_enemy{}; Bytes state; };
Gate gate(const Scene& scene, const sim::PartitionExecutor& executor, const int ticks) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    for (int tick = 0; tick < ticks; ++tick) take(session.step(executor));
    Gate result;
    const auto pad = session.unit_state(4);
    result.allowed = take(session.pad_build_allowed(1, 4));
    result.revealed_owner = session.fog_cells()->revealed(0, pad->position);
    result.revealed_enemy = session.fog_cells()->revealed(1, pad->position);
    result.state = session.canonical_state_bytes();
    return result;
}

void pad_gates() {
    auto field = make_field(std::vector<std::string>(64, std::string(64, '.')));
    const sim::InlineExecutor serial;
    // In the base: the headquarters (range 300) reveals the pad 100 away; nothing else reveals it.
    const auto inside = gate(make_scene(field.terrain, {}), serial, 1);
    expect(inside.allowed && inside.revealed_owner && !inside.revealed_enemy,
        "LC-86: a pad inside a headquarters' reveal circle is revealed to its owner (and not to the enemy), so its build is allowed");
    // The case that fails without the structure rows: the same base, the table static types have without this change.
    Layout none; none.static_sensors = false;
    const auto before = gate(make_scene(field.terrain, none), serial, 1);
    expect(!before.allowed && !before.revealed_owner,
        "LC-86: without sensor rows for placed structures the same pad is not revealed and its build is refused");
    // Outside every revealer: the pad 600 away from the headquarters, and nothing of its own to reveal it.
    Layout far; far.pad_x = 1010; far.pad_y = 590;
    const auto outside = gate(make_scene(field.terrain, far), serial, 1);
    expect(!outside.allowed && !outside.revealed_owner,
        "LC-86: a pad outside every reveal circle is refused even with the structure rows");
    // A pad with its own REVEAL (stock build pads carry range 100) reveals its own cell to its owner.
    Layout own = far; own.pad_reveals = true; own.hq_reveals = false;
    const auto reveals = gate(make_scene(field.terrain, own), serial, 1);
    expect(reveals.allowed && reveals.revealed_owner && !reveals.revealed_enemy,
        "LC-86: a pad that reveals reveals its own cell to its owner");
    // The circle is bounded: a pad just beyond the range stays fogged (range 300 from (410,190); the pad's cell is 340 away).
    Layout edge; edge.pad_x = 750; edge.pad_y = 190; edge.hq_range = 300;
    const auto beyond = gate(make_scene(field.terrain, edge), serial, 1);
    expect(!beyond.revealed_owner, "LC-86: a structure reveals out to its range and not beyond");
    // 1/2/4/8 workers and reversed partitions end in one state.
    const auto reference = gate(make_scene(field.terrain, {}), serial, 40);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        expect(gate(make_scene(field.terrain, {}), threads, 40).state == reference.state,
            "a base with structure reveal ends in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(gate(make_scene(field.terrain, {}), reverse, 40).state == reference.state,
            "a base with structure reveal ends in one state with reversed partitions");
    }
}

// V-20 (#6184): a reveal-all command reveals every cell of the recipient's fog grid from the next publication, in a land
// session as in a space one. The command lists no unit; it used to fall through the land command loop and do nothing.
struct RevealRun { std::vector<bool> p1_all_revealed; bool p2_has_fog{}; Bytes state; Bytes checkpoint; Bytes land_checkpoint; };
bool grid_fully_revealed(const TacticalSession& session, const std::size_t player_index) {
    const auto values = session.fog_cells()->values(player_index);
    return !values.empty() && std::none_of(values.begin(), values.end(), [](const std::uint8_t cell) { return cell == 0; });
}
RevealRun reveal_run(const Scene& scene, const sim::PartitionExecutor& executor, const int ticks, const std::uint64_t at) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    must(session.submit({{at, 1, 1}, {}, RevealAllPayload{1}}));
    RevealRun result;
    for (int tick = 0; tick < ticks; ++tick) {
        take(session.step(executor));
        result.p1_all_revealed.push_back(grid_fully_revealed(session, 0));
    }
    result.p2_has_fog = !grid_fully_revealed(session, 1);
    result.state = session.canonical_state_bytes();
    result.checkpoint = take(session.save_checkpoint_state());
    result.land_checkpoint = take(session.save_land_checkpoint_state());
    return result;
}

void reveal_all_command() {
    auto field = make_field(std::vector<std::string>(64, std::string(64, '.')));
    const auto scene = make_scene(field.terrain, {});
    const sim::InlineExecutor serial;
    constexpr std::uint64_t at = 5;
    const auto run = reveal_run(scene, serial, 12, at);
    // Step i publishes completed tick i + 1: the command is read at tick 5, so the first publication that can show it is 6.
    bool early = false, later = true;
    for (std::size_t i = 0; i < run.p1_all_revealed.size(); ++i) {
        if (i + 1 <= at && run.p1_all_revealed[i]) early = true;
        if (i + 1 > at && !run.p1_all_revealed[i]) later = false;
    }
    expect(!early, "V-20: a land grid is not fully revealed before the reveal-all command's tick");
    expect(later, "V-20: a reveal-all in a land session reveals every cell of the recipient's grid from the next publication");
    expect(run.p2_has_fog, "V-20: the other player's grid keeps its fog");
    const auto none = reveal_run(scene, serial, 12, 1000);
    expect(std::none_of(none.p1_all_revealed.begin(), none.p1_all_revealed.end(), [](const bool revealed) { return revealed; }),
        "V-20: without the command the land grid is not fully revealed (control)");
    expect(none.state != run.state, "V-20: the full reveal is part of the land state hash");
    // 1/2/4/8 workers and reversed partitions end in one state.
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto other = reveal_run(scene, threads, 12, at);
        expect(other.state == run.state && other.p1_all_revealed == run.p1_all_revealed,
            "V-20: a land reveal-all ends in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(reveal_run(scene, reverse, 12, at).state == run.state, "V-20: a land reveal-all ends in one state with reversed partitions");
    }
    // A checkpoint taken after the command restores the full reveal and continues identically to the uninterrupted run.
    auto restored = take(TacticalSession::create(scene.setup, scene.content));
    must(restored.load_checkpoint_state(run.checkpoint));
    must(restored.load_land_checkpoint_state(run.land_checkpoint));
    expect(grid_fully_revealed(restored, 0) && !grid_fully_revealed(restored, 1), "V-20: the full reveal restores from a checkpoint");
    expect(restored.canonical_state_bytes() == run.state, "V-20: the restored land session has the saved state");
    auto straight = take(TacticalSession::create(scene.setup, scene.content));
    must(straight.submit({{at, 1, 1}, {}, RevealAllPayload{1}}));
    for (int tick = 0; tick < 12; ++tick) take(straight.step(serial));
    for (int tick = 0; tick < 6; ++tick) { take(straight.step(serial)); take(restored.step(serial)); }
    expect(straight.canonical_state_bytes() == restored.canonical_state_bytes() && grid_fully_revealed(restored, 0),
        "V-20: a land session restored after the reveal continues byte-equal to the uninterrupted run");
}

// V-20 (#6184), #9426: the land submit gate admits the reveal-all and beacon payloads and nothing else that lists no unit:
// quit, retreat and retreat-cinematic payloads are still refused with the land gate's own diagnostic.
void unit_less_payloads_stay_refused() {
    auto field = make_field(std::vector<std::string>(64, std::string(64, '.')));
    const auto scene = make_scene(field.terrain, {});
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    expect(session.submit({{5, 1, 1}, {}, RevealAllPayload{1}}).has_value(), "V-20: the land gate admits a reveal-all payload");
    const auto refused = [&](const CommandPayload& payload, const char* name) {
        const auto result = session.submit({{5, 1, 2}, {}, payload});
        expect(!result && result.error().message.find("land sessions accept") != std::string::npos,
            name);
    };
    refused(QuitPayload{}, "V-20: the land gate still refuses a quit payload");
    expect(session.submit({{5, 1, 3}, {}, BeaconPayload{}}).has_value(), "#9426: the land gate admits a beacon payload");
    refused(RetreatPayload{}, "V-20: the land gate still refuses a retreat payload");
    refused(RetreatCinematicPayload{}, "V-20: the land gate still refuses a retreat-cinematic payload");
}

// #9426 (HCB-12): the beacon is a land battle command with the space rules: one slot per issuer (a new placement replaces the
// old one), a lifetime in frames from the setup rule (resolved from Beacon_Lifetime_In_Secs by the start), an allied-only
// publication, and a rejection for an issuer without a rule. The placement-delay gate is presentation (BeaconPlacementGate).
constexpr TypeId beacon_a = 301, beacon_b = 302;
constexpr std::uint32_t life_a = 9, life_b = 5;
Scene beacon_scene(const std::shared_ptr<const LandTerrain>& terrain, const bool allied) {
    auto scene = make_scene(terrain, {});
    scene.setup.beacon_rules = {{1, beacon_a, life_a}, {2, beacon_b, life_b}};
    if (allied) scene.setup.players[1].team_id = scene.setup.players[0].team_id;
    return scene;
}
struct BeaconRun { std::vector<std::vector<BeaconState>> own, other, outsider; std::vector<bool> rejected; Bytes state; Bytes checkpoint; Bytes land_checkpoint; };
BeaconRun beacon_run(const Scene& scene, const sim::PartitionExecutor& executor, const int ticks, const bool late_second) {
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    const sim::math::Vec3 first{whole(100), whole(200), {}}, replacement{whole(300), whole(400), {}}, rival{whole(500), whole(600), {}};
    must(session.submit({{1, 1, 1}, {}, BeaconPayload{first}}));
    must(session.submit({{3, 1, 2}, {}, BeaconPayload{replacement}}));
    must(session.submit({{3, 2, 1}, {}, BeaconPayload{rival}}));
    if (late_second) must(session.submit({{12, 1, 3}, {}, BeaconPayload{first}}));
    BeaconRun result;
    for (int tick = 0; tick < ticks; ++tick) {
        const auto stepped = take(session.step(executor));
        const auto snapshot = session.snapshot();
        result.own.push_back(snapshot->visible_beacons(1));
        result.other.push_back(snapshot->visible_beacons(2));
        result.outsider.push_back(snapshot->visible_beacons(3));
        result.rejected.push_back(std::any_of(stepped.snapshot->events().begin(), stepped.snapshot->events().end(), [](const auto& event) {
            return event.kind == EventKind::order_rejected && event.reason == RejectReason::beacon_unavailable; }));
    }
    result.state = session.canonical_state_bytes();
    result.checkpoint = take(session.save_checkpoint_state());
    result.land_checkpoint = take(session.save_land_checkpoint_state());
    return result;
}

void land_beacon_rules() {
    auto field = make_field(std::vector<std::string>(64, std::string(64, '.')));
    const sim::InlineExecutor serial;
    // Hostile players (the stock scene: teams 1, 2, 3): only the placing issuer sees its own beacon.
    const auto hostile = beacon_run(beacon_scene(field.terrain, false), serial, 14, false);
    // Step i publishes completed tick i + 1; a command at tick t is read by step t and first published by snapshot t + 1.
    expect(hostile.own[0].empty() && hostile.own[1].size() == 1 && hostile.own[1].front().position.x == whole(100)
            && hostile.own[1].front().type == beacon_a && hostile.own[1].front().placed_tick == 1
            && hostile.own[1].front().expires_tick == 1 + life_a,
        "#9426: a land beacon appears from the next publication with the issuer's rule type and the rule's lifetime in frames");
    expect(hostile.other[1].empty() && hostile.other[4].size() == 1 && hostile.other[4].front().player == 2,
        "#9426: a hostile issuer sees no land beacon of the other side (HCB-12c)");
    expect(std::all_of(hostile.outsider.begin(), hostile.outsider.end(), [](const auto& rows) { return rows.empty(); }),
        "#9426: a player on no beacon team sees no land beacon");
    expect(hostile.own[3].size() == 1 && hostile.own[3].front().position.x == whole(300) && hostile.own[3].front().sequence == 2
            && hostile.own[3].front().expires_tick == 3 + life_a,
        "#9426: a second land placement by one issuer replaces the first (one slot per player) with a fresh lifetime");
    // The other issuer's placement leaves the first issuer's slot alone; each deadline is its own.
    expect(hostile.own[3].size() == 1 && hostile.other[3].size() == 1 && hostile.other[3].front().expires_tick == 3 + life_b,
        "#9426: land beacon slots are independent per issuer");
    // Expiry: the deadline is the placement tick plus the lifetime (HCB-12d), exact to the frame.
    const auto live_at = [&](const std::vector<std::vector<BeaconState>>& rows, const std::size_t publication) { return rows[publication - 1].size(); };
    expect(live_at(hostile.other, 3 + life_b) == 1 && live_at(hostile.other, 3 + life_b + 1) == 0,
        "#9426: a land beacon is removed at its exact deadline");
    expect(live_at(hostile.own, 3 + life_a) == 1 && live_at(hostile.own, 3 + life_a + 1) == 0,
        "#9426: the first issuer's land beacon is removed at its own deadline");
    expect(std::none_of(hostile.rejected.begin(), hostile.rejected.end(), [](const bool value) { return value; }),
        "#9426: an issuer with a rule is never rejected");
    // Allies (players 1 and 2 on one team) see each other's beacons; the outsider still sees none (HCB-12c).
    const auto allied = beacon_run(beacon_scene(field.terrain, true), serial, 14, false);
    expect(allied.other[1].size() == 1 && allied.other[1].front().player == 1 && allied.own[4].size() == 2
            && allied.own[4].front().player == 1 && allied.own[4].back().player == 2,
        "#9426: allied players see each other's land beacons, in ascending issuer order");
    expect(std::all_of(allied.outsider.begin(), allied.outsider.end(), [](const auto& rows) { return rows.empty(); }),
        "#9426: an unallied player sees no land beacon in an allied match");
    // An issuer without a rule gets the allocated rejection and no record.
    auto without = beacon_scene(field.terrain, false);
    without.setup.beacon_rules = {{2, beacon_b, life_b}};
    const auto refused = beacon_run(without, serial, 6, false);
    expect(refused.rejected[1] && refused.rejected[3] && std::all_of(refused.own.begin(), refused.own.end(), [](const auto& rows) { return rows.empty(); })
            && refused.other[4].size() == 1,
        "#9426: a land issuer without a beacon rule is rejected (beacon_unavailable) and creates no record");
    // A command that lists a unit is not a beacon: the shared shape check still refuses it.
    {
        auto session = take(TacticalSession::create(beacon_scene(field.terrain, false).setup, beacon_scene(field.terrain, false).content));
        expect(!session.submit({{2, 1, 1}, {1}, BeaconPayload{}}), "#9426: a land beacon command lists no unit");
        expect(!session.submit({{2, 1, 2}, {}, BeaconPayload{{Fixed::from_raw(std::int64_t{1} << 43), {}, {}}}}),
            "#9426: a land beacon position keeps the command coordinate bound");
    }
    // The beacon is part of the land state hash, and a land checkpoint taken while it is live restores it.
    const auto none = beacon_run(beacon_scene(field.terrain, false), serial, 4, false);
    const auto placed_at = [&](const std::int64_t x) {
        auto session = take(TacticalSession::create(beacon_scene(field.terrain, false).setup, beacon_scene(field.terrain, false).content));
        must(session.submit({{1, 1, 1}, {}, BeaconPayload{{whole(x), whole(200), {}}}}));
        for (int tick = 0; tick < 3; ++tick) take(session.step(serial));
        return session.canonical_state_bytes();
    };
    expect(placed_at(100) != placed_at(150) && placed_at(100) == placed_at(100),
        "#9426: a live beacon's position is part of the land state hash");
    auto restored = take(TacticalSession::create(beacon_scene(field.terrain, false).setup, beacon_scene(field.terrain, false).content));
    must(restored.load_checkpoint_state(none.checkpoint));
    must(restored.load_land_checkpoint_state(none.land_checkpoint));
    expect(restored.canonical_state_bytes() == none.state && restored.snapshot()->visible_beacons(1).size() == 1,
        "#9426: a land checkpoint restores the live beacon");
    // 1/2/4/8 workers and reversed partitions end in one state, with a placement that replaces a live beacon mid-run.
    const auto reference = beacon_run(beacon_scene(field.terrain, true), serial, 20, true);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter threads(workers);
        const auto other = beacon_run(beacon_scene(field.terrain, true), threads, 20, true);
        expect(other.state == reference.state && other.own == reference.own && other.other == reference.other,
            "#9426: land beacons end in one state at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(beacon_run(beacon_scene(field.terrain, true), reverse, 20, true).state == reference.state,
            "#9426: land beacons end in one state with reversed partitions");
    }
}

void marker_fog_publication() {
    auto field = make_field(std::vector<std::string>(64, std::string(64, '.')));
    auto scene = make_scene(field.terrain, {});
    auto marker = structure_row("synthetic-pad", false, {});
    marker.hide_when_fogged = true;
    scene.content.sensors = skirmish::land_static_sensor_table({marker}, scene.content.land.static_objects);
    auto session = take(TacticalSession::create(scene.setup, scene.content));
    const auto check = [&] {
        const auto instances = session.snapshot()->instances();
        const auto pad = std::find_if(instances.begin(), instances.end(), [](const auto& row) { return row.entity_id == 4; });
        const auto hq = std::find_if(instances.begin(), instances.end(), [](const auto& row) { return row.entity_id == 3; });
        return pad != instances.end() && pad->hide_when_fogged && hq != instances.end() && !hq->hide_when_fogged;
    };
    expect(check(), "initial land snapshot publishes marker hide behavior");
    take(session.step(sim::InlineExecutor{}));
    expect(check(), "later land snapshots retain marker hide behavior");
}
}

int main() {
    try {
        sensor_rows();
        pad_gates();
        reveal_all_command();
        unit_less_payloads_stay_refused();
        land_beacon_rules();
        marker_fog_publication();
        return checks.finish();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
}
