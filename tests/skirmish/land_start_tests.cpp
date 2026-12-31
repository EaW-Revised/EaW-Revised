#include "eawr/skirmish/land_start.hpp"
#include "../../apps/viewer/src/live_session_fleets.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/skirmish/land_content.hpp"
#include "eawr/skirmish/land_flag.hpp"
#include "eawr/skirmish/setup_facts.hpp"
#include "eawr/core/host_probe.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/core/sha256.hpp"
#include "eawr/core/text.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/platform/live_session.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/match_identity.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/sim/tactical/land_abilities.hpp"
#include "eawr/sim/tactical/land_path.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/sim/math/trig.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/checkpoint/tactical.hpp"
#include "../support/check.hpp"
#include "../support/env.hpp"
#include "../support/reverse_partition_executor.hpp"
#include "../support/temp_dir.hpp"
#include "setup_facts_memory.hpp"
#include "setup_map_golden.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace eawr;
using namespace sim::tactical;
using sim::math::Fixed;
testing::Checker checks;
void expect(bool ok, const char* message) { checks.check(ok, message, std::cerr); }
template<class T> T take(core::Result<T> value) {
    if (!value) throw std::runtime_error(value.error().message);
    return std::move(value).value();
}
Fixed whole(std::int64_t n) { return Fixed::from_raw(n * Fixed::scale); }

units::CollisionMesh collision_fixture(std::vector<std::array<sim::math::Vec3, 3>> triangles) {
    std::vector<sim::math::Vec3> vertices;
    std::vector<units::IndexedCollisionTriangles::Indices> indices;
    for (const auto& triangle : triangles) {
        units::IndexedCollisionTriangles::Indices corners{};
        for (std::size_t corner = 0; corner < triangle.size(); ++corner) {
            corners[corner] = static_cast<std::uint32_t>(vertices.size());
            vertices.push_back(triangle[corner]);
        }
        indices.push_back(corners);
    }
    units::CollisionMesh result;
    result.triangles = units::IndexedCollisionTriangles(std::move(vertices), std::move(indices));
    return result;
}

skirmish::LandStartBindings explicit_bindings(const units::UnitTables& tables) {
    skirmish::LandStartBindings bindings;
    bindings.identity[0] = 71;
    bindings.land.clear_bit = 1;
    bindings.land.contacts = {4096, 1, Fixed::from_ratio(1, 3).value(), whole(1)};
    std::set<std::string> classes;
    for (const auto& company : tables.land_companies) {
        LandCompanyBinding binding;
        binding.type = skirmish::type_id(company.id); binding.company = company;
        binding.effective_team_max_speed = company.team_max_speed;
        binding.formation_spacing = Fixed::from_ratio(1, 5).value();
        for (const auto& member : company.members) {
            classes.insert(member.movement_class);
            // Explicit synthetic physical inputs: installed coverage tests L3's data/marker
            // path, not the pending L2b stock locomotion/collision adapter.
            binding.members.push_back({skirmish::type_id(member.type), {whole(40), whole(120), whole(150), whole(2), whole(1), false}, 0, {}, {}, {}});
        }
        bindings.land.companies.push_back(std::move(binding));
    }
    for (const auto& name : classes) bindings.movement_masks.push_back({name, 0xffffffffU});
    for (std::uint32_t player = 1; player <= 8; ++player) bindings.last_known_capacity[player] = 50;
    return bindings;
}

std::vector<std::uint8_t> run(const skirmish::LandStart& built, std::size_t workers, bool reverse = false) {
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    const auto squads = session.land_movement()->squads();
    expect(!squads.empty(), "land start actually creates squads");
    bool ordered = false;
    sim::EntityId moving{};
    sim::math::Vec2 before{};
    const bool authored_forward = std::count_if(built.start.setup.players.begin(), built.start.setup.players.end(),
        [](const auto& player) { return player.commandable(); }) == 8;
    for (const auto& squad : squads) {
        const auto root = session.unit_state(squad.object);
        if (!root || root->owner != 1) continue;
        auto destination = sim::math::Vec3{Fixed::from_raw(squad.position.x.raw() + 40 * Fixed::scale), squad.position.y, {}};
        if (authored_forward) {
            const auto axis = sim::math::sin_cos_turn(squad.facing);
            Fixed dx, dy;
            if (!sim::math::try_multiply(whole(40), axis.cosine, dx)
                || !sim::math::try_multiply(whole(40), axis.sine, dy)
                || !sim::math::try_add(squad.position.x, dx, destination.x)
                || !sim::math::try_add(squad.position.y, dy, destination.y)) throw std::runtime_error("forward target overflow");
        }
        auto command = session.submit({{0, root->owner, squad.object}, {squad.object}, MovePayload{destination}});
        if (!command) throw std::runtime_error(command.error().message);
        moving = squad.object; before = squad.position; ordered = true; break;
    }
    expect(ordered, "human has a company to command");
    platform::ThreadWorkerAdapter executor(workers);
    test_support::ReverseOrderExecutor reversed(workers);
    const bool diagnose = workers == 1 && !reverse && authored_forward;
    if (diagnose) std::cout << "#4840 Dantooine movement witness follows the authored forward axis "
        "and requires more than ten units\n";
    const auto trace = [&] {
        if (!diagnose) return;
        const auto* motion = session.land_movement();
        const auto squad = std::find_if(motion->squads().begin(), motion->squads().end(),
            [&](const auto& row) { return row.object == moving; });
        if (squad == motion->squads().end()) return;
        const auto index = static_cast<std::size_t>(squad - motion->squads().begin());
        const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
        std::cout << "Dantooine diagnostic tick=" << session.completed_tick() << " root=" << moving
            << " xy=" << real(squad->position.x) << ',' << real(squad->position.y)
            << " speed=" << real(squad->speed) << " order=" << static_cast<unsigned>(squad->order)
            << " path=" << static_cast<unsigned>(squad->path.status) << " next=" << squad->next_node
            << '/' << squad->path.nodes.size() << " rear=" << real(squad->rear_extent) << '\n';
        const auto axis = sim::math::sin_cos_turn(squad->facing);
        for (const auto& member : motion->members()) if (member.squad == index) {
            Fixed dx, dy, x, y, lag;
            if (!sim::math::try_subtract(squad->position.x, member.position.x, dx)
                || !sim::math::try_subtract(squad->position.y, member.position.y, dy)
                || !sim::math::try_multiply(dx, axis.cosine, x)
                || !sim::math::try_multiply(dy, axis.sine, y)
                || !sim::math::try_add(x, y, lag)) throw std::runtime_error("diagnostic lag overflow");
            std::cout << " member=" << member.object << " xy=" << real(member.position.x) << ',' << real(member.position.y)
                << " lag=" << real(lag) << " slot=" << real(member.slot.x) << ',' << real(member.slot.y)
                << " terrain=" << member.terrain_blocked << " lock=" << member.collision_lock << '\n';
        }
        for (const auto& node : squad->path.nodes) std::cout << " node=" << real(node.x) << ',' << real(node.y);
        std::cout << '\n';
        for (const auto& contact : motion->contacts()) {
            const auto relevant = [&](sim::EntityId id) {
                return id == moving || std::any_of(motion->members().begin(), motion->members().end(),
                    [&](const auto& member) { return member.object == id && member.squad == index; });
            };
            if (relevant(contact.first) || relevant(contact.second)) std::cout << " contact=" << contact.first << ',' << contact.second
                << " kind=" << static_cast<unsigned>(contact.kind) << " state=" << static_cast<unsigned>(contact.state) << '\n';
        }
    };
    trace();
    for (int tick = 0; tick < 300; ++tick) {
        take(session.step(reverse ? static_cast<const sim::PartitionExecutor&>(reversed) : executor));
        if (tick < 12 || tick == 49 || tick == 109 || tick == 149 || tick == 299) trace();
        if (tick == 149) {
            const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(built.start.setup.content_identity)));
            auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(built.start.setup.content_identity),
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, built.content); }, executor));
            expect(restored.session.canonical_state_bytes() == session.canonical_state_bytes(), "authored land static state restores exactly");
            session = std::move(restored.session);
        }
    }
    const auto final = std::find_if(session.land_movement()->squads().begin(), session.land_movement()->squads().end(),
        [&](const auto& squad) { return squad.object == moving; });
    Fixed moved;
    const bool measured = final != session.land_movement()->squads().end()
        && sim::math::try_length({Fixed::from_raw(final->position.x.raw() - before.x.raw()),
            Fixed::from_raw(final->position.y.raw() - before.y.raw())}, moved);
    expect(measured && moved > whole(10), "session-created authored company moves more than ten units after a move order");
    auto replay = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), built.content));
    for (int tick = 0; tick < 300; ++tick) take(replay.step(executor));
    expect(replay.canonical_state_bytes() == session.canonical_state_bytes(), "authored land replay preserves static occupants and movement");
    return session.canonical_state_bytes();
}

void compare(const skirmish::Fixture& fixture, const skirmish::LandStartInputs& inputs,
    const skirmish::LandStartBindings& bindings) {
    const auto built = take(skirmish::build_land_start(fixture, inputs, bindings));
    const auto repeated = take(skirmish::build_land_start(fixture, inputs, bindings));
    TacticalReplay first; first.setup = built.start.setup;
    TacticalReplay second; second.setup = repeated.start.setup;
    expect(take(write_replay(first)) == take(write_replay(second)), "same inputs produce identical land setup bytes");
    // Compare the complete start census with the existing serializer using a space
    // projection solely for serialization (the production land census is richer than setup).
    const auto census = [](const skirmish::SkirmishStart& start) {
        auto projection = start.setup; projection.domain = BattleDomain::space;
        projection.units.clear();
        for (const auto& unit : start.units) projection.units.push_back(unit.state);
        return take(skirmish::census_json(projection, &start));
    };
    expect(census(built.start) == census(repeated.start), "complete markers, named units and ownership census are deterministic");
    expect(built.notes == repeated.notes, "start notes are deterministic");
    expect(built.start.setup.domain == BattleDomain::land, "start has land battle domain");
    const auto baseline = run(built, 1);
    for (const std::size_t workers : {2U, 4U, 8U}) expect(run(built, workers) == baseline, "land moves are equal on 1/2/4/8 workers");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) expect(run(built, workers, true) == baseline, "300 land ticks equal with reversed partitions");
}

skirmish::LandContentInputs adapter_inputs(const units::UnitTables& tables) {
    auto inputs = skirmish::authored_land_content_inputs(tables);
    expect(inputs.has_value(), "authored land content inputs build");
    return inputs ? std::move(inputs.value()) : skirmish::LandContentInputs{};
}

void authored_open_ground_rear(const skirmish::LandStart& built) {
    const auto& authored = built.content;
    auto content = authored;
    LandTerrainInput field;
    field.width = field.height = 256; field.spacing = whole(20);
    field.heights.resize(256 * 256); field.surfaces.resize(256 * 256);
    field.passability.assign(256 * 256, authored.land.clear_bit);
    field.movement_masks.assign(authored.land_terrain->movement_masks().begin(), authored.land_terrain->movement_masks().end());
    content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(field))));
    content.land.static_objects.clear(); content.land.occupations.clear(); content.land.initial_pad_children.clear();
    const sim::InlineExecutor serial;
    for (const auto& company : authored.land.companies) {
        if (company.company.members.size() < 2) continue;
        // Place a stationary authored member first at the same requested origin.
        // The session's collision-aware spawn search must adjust the next parent;
        // its remaining members then exercise a nonzero ideal rear on clear terrain.
        content.land.companies = authored.land.companies;
        auto stationary = company;
        stationary.type = skirmish::type_id("mod-open-ground-spawn-body");
        stationary.company.id = "mod-open-ground-spawn-body";
        stationary.company.members.resize(1); stationary.members.resize(1);
        stationary.company.members.front().create_team = false;
        content.land.companies.push_back(std::move(stationary));
        auto setup = built.start.setup; setup.units.clear();
        setup.free_garrisons.clear(); // two test companies only: the start's free garrison names companies that are gone
        UnitState root; root.entity_id = 1; root.owner = 1; root.type_id = content.land.companies.back().type;
        root.position = {whole(1000), whole(1000), {}}; setup.units.push_back(root);
        root.entity_id = 2; root.type_id = company.type; setup.units.push_back(root);
        auto session = take(TacticalSession::create(setup, content));
        const auto squads = session.land_movement()->squads();
        const auto found = std::find_if(squads.begin(), squads.end(), [](const auto& squad) { return squad.object == 2; });
        if (found == squads.end()) continue;
        const auto index = static_cast<std::size_t>(found - squads.begin());
        const auto& squad = *found;
        Fixed expected;
        for (const auto& member : session.land_movement()->members()) if (member.squad == index)
            expected = std::max(expected, Fixed::from_raw(-member.slot.x.raw()));
        // Select an authored formation which exercises the missing nonzero producer.
        // No rear extent or member slot is supplied by the test.
        if (expected <= Fixed{}) continue;
        expect(squad.rear_extent == expected, "session derives the ideal rear extent from authored formation slots");
        const auto before = squad.position;
        const auto submitted = session.submit({{0, 1, 1}, {squad.object},
            MovePayload{{Fixed::from_raw(before.x.raw() + 40 * Fixed::scale), before.y, {}}}});
        if (!submitted) throw std::runtime_error(submitted.error().message);
        for (int tick = 0; tick < 300; ++tick) take(session.step(serial));
        const auto after = session.land_movement()->squads()[index].position;
        Fixed moved;
        expect(sim::math::try_length({Fixed::from_raw(after.x.raw() - before.x.raw()),
            Fixed::from_raw(after.y.raw() - before.y.raw())}, moved) && moved > whole(10),
            "session-created authored squad with a nonzero rear box moves more than ten units on open ground");
        std::cout << "open-ground rear regression company=" << company.company.id
            << " rear_raw=" << expected.raw() << " moved_raw=" << moved.raw() << '\n';
        return;
    }
    expect(false, "installed authored companies supply a nonzero rear-extent regression witness");
}

// LC-83, WLPA-06: the stock generic container authors no size class, its members do. The company finds a route and walks it,
// also after a restore.
void stock_generic_team_moves(const skirmish::LandStart& authored, const units::UnitTables& tables, const skirmish::LandContentInputs& gates,
    const std::string& name) {
    const std::array<std::string, 1> selected{name};
    auto bound = take(skirmish::build_land_bindings(tables, selected, gates));
    LandTerrainInput field;
    field.width = field.height = 128; field.spacing = whole(20);
    field.heights.resize(128 * 128); field.surfaces.resize(128 * 128);
    field.passability.assign(128 * 128, authored.content.land.clear_bit);
    field.movement_masks = bound.movement_masks;
    TacticalContent content;
    content.domain = BattleDomain::land;
    content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(field))));
    content.land.clear_bit = authored.content.land.clear_bit; content.land.contacts = authored.content.land.contacts;
    content.land.companies = bound.land.companies;
    TacticalSetup setup;
    setup.domain = BattleDomain::land; setup.content_identity[0] = 83;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    for (const std::uint32_t side : {1U, 2U}) {
        UnitState root; root.entity_id = side; root.owner = side; root.type_id = content.land.companies.front().type;
        root.position = {whole(1000), whole(side == 1 ? 600 : 1800), {}};
        setup.units.push_back(root);
    }
    auto session = take(TacticalSession::create(setup, content));
    const sim::InlineExecutor serial;
    // Orders the first company to a point beside the last one; true when a member has walked most of the way.
    const auto walks_to = [&](const std::int64_t x, const std::uint32_t sequence) {
        const auto start = session.land_movement()->checkpoint();
        testing::require(!start.squads.empty() && start.squads.front().generic_team, "a stock generic team");
        const auto submitted = session.submit({{session.completed_tick(), 1, sequence}, {start.squads.front().object},
            MovePayload{{whole(x), whole(600), {}}}});
        if (!submitted) throw std::runtime_error(submitted.error().message);
        for (int tick = 0; tick < 1500; ++tick) {
            take(session.step(serial));
            const auto now = session.land_movement()->members();
            for (std::size_t i = 0; i < now.size() && i < start.members.size(); ++i) {
                if (now[i].squad != 0) continue;
                Fixed walked;
                if (sim::math::try_length({Fixed::from_raw(now[i].position.x.raw() - start.members[i].position.x.raw()),
                        Fixed::from_raw(now[i].position.y.raw() - start.members[i].position.y.raw())}, walked) && walked > whole(120)) return true;
            }
        }
        return false;
    };
    expect(walks_to(1200, 1), "LC-83: a stock generic team ordered 200 units over open ground walks there");
    const auto bytes = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
        checkpoint::default_seats(setup), checkpoint::tactical_identities(setup.content_identity)));
    auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, checkpoint::tactical_identities(setup.content_identity),
        [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, content); }, serial));
    session = std::move(loaded.session);
    expect(walks_to(1000, 2), "LC-83: and walks back after a restore");
}

// #10946: the menu lists a mod's land maps from their headers. A decode (and the whole read it needs) happens for the one
// map that is then chosen, never for the list. Counts work, not time.
void lazy_land_list_contract() {
    namespace lp = eawr::core::load_profile;
    constexpr std::size_t map_count = 64;
    constexpr std::uint32_t body_bytes = 256U * 1024U;
    const auto directory = std::filesystem::temp_directory_path()
        / ("eawr-land-list-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory / "art/maps");
    for (std::size_t index = 0; index < map_count; ++index) {
        std::string file_bytes, root;
        const auto integer = [](std::string& out, const std::uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (8U * i)) & 255U));
        };
        const auto field = [&](const char id, const std::uint32_t value) { root.push_back(id); root.push_back(4); integer(root, value); };
        field(0, 0x0201); field(1, 1); field(2, 4); field(3, 1);
        root.push_back(11); root.push_back(1); root.push_back(0);
        const std::string name = "M" + std::to_string(index);
        root.push_back(8); root.push_back(static_cast<char>(2 * (name.size() + 1)));
        for (const char c : name) { root.push_back(c); root.push_back(0); }
        root.push_back(0); root.push_back(0);
        integer(file_bytes, 0); integer(file_bytes, static_cast<std::uint32_t>(root.size())); file_bytes += root;
        integer(file_bytes, 3); integer(file_bytes, 28); integer(file_bytes, 3); // three team starts behind the header
        for (std::uint32_t value = 0; value < 6; ++value) integer(file_bytes, std::bit_cast<std::uint32_t>(static_cast<float>(value)));
        integer(file_bytes, 99); integer(file_bytes, body_bytes); file_bytes.append(body_bytes, '\0');
        std::ofstream file(directory / "art/maps" / ("_mp_land_many_" + std::to_string(index) + ".ted"), std::ios::binary);
        file.write(file_bytes.data(), static_cast<std::streamsize>(file_bytes.size()));
    }
    std::filesystem::create_directories(directory / "art/textures");
    std::ofstream(directory / "art/textures/_mp_land_many_0.dds", std::ios::binary) << "picture";
    const vfs::MountSpec mount{.layer_id = "synthetic-land-list", .data_root = directory, .loose_logical_prefix = "data", .active_archives = {}};
    auto filesystem = std::make_shared<const vfs::Vfs>(take(vfs::Vfs::mount(std::span(&mount, 1))));
    const auto catalog = std::make_shared<const data::Catalog>();
    const auto store = std::make_shared<setup_facts_test::MemoryFacts>();
    const auto counted = [](const lp::Recording& recording, const lp::Counter counter) {
        return recording.counters[static_cast<std::size_t>(counter)];
    };

    lp::Recording listing;
    lp::active = &listing;
    auto listed = take(skirmish::land_setup_map_headers(*filesystem, *catalog, {}, 1, store.get())); // one worker: the recorder is per thread
    lp::active = nullptr;
    expect(listed.size() == map_count, "every land map of the fixture is listed");
    expect(std::all_of(listed.begin(), listed.end(), [](const auto& map) {
        return map.pending && map.domain == BattleDomain::land && map.teams.empty() && map.unavailable.empty()
            && map.metadata.capacity == 4U && map.name.starts_with("M")
            && map.metadata.start_positions && map.metadata.start_positions->size() == 3 && map.metadata.start_positions->at(2).y == 5.0F;
    }), "a listed land map carries its header's name and metadata and is pending");
    expect(counted(listing, lp::Counter::map_decodes) == 0, "listing the land maps decodes no map");
    expect(counted(listing, lp::Counter::map_list_read_bytes) <= map_count * 64U * 1024U,
        "listing reads at most a header prefix of each map");
    const auto domain = take(skirmish::setup_domain_maps(*filesystem, *catalog, {}, true));
    expect(domain.size() == map_count && std::all_of(domain.begin(), domain.end(), [](const auto& map) { return map.pending; }),
        "the setup list carries the land maps as pending entries");
    expect(store->puts["land-entry"] == 0, "no land entry is built for the list");

    const auto resolve = skirmish::land_setup_resolver(filesystem, catalog, store);
    lp::Recording selecting;
    lp::active = &selecting;
    auto chosen = listed.front();
    resolve->resolve(chosen);
    const auto first_read = counted(selecting, lp::Counter::map_decodes);
    auto again = listed.front();
    resolve->resolve(again);
    lp::active = nullptr;
    expect(!chosen.pending && chosen.name == listed.front().name, "choosing a map reads it");
    // WSS-10: a land map takes the picture named after it, listed and chosen; a map without one has none.
    expect(listed.front().preview_path == "data/art/textures/_mp_land_many_0.dds" && chosen.preview_path == listed.front().preview_path
            && listed.back().preview_path.empty(),
        "a land map carries the preview picture named after it");
    // The fixture has no XML, so the read ends in the map's own reason; the entry says so instead of staying pending.
    expect(!chosen.unavailable.empty() && chosen.unavailable == again.unavailable && !again.pending,
        "a map that cannot start says why, the same way the second time");
    // The entry, the land inputs and the shared start inputs take one decode; the other 63 maps stay unread.
    expect(first_read == 1, "choosing decodes only the chosen map, once");
    expect(counted(selecting, lp::Counter::map_decodes) == first_read, "choosing it again decodes nothing");
    expect(store->puts["land-entry"] == 1, "only the chosen map's entry is stored");
    const auto relisted = take(skirmish::land_setup_map_headers(*filesystem, *catalog, {}, 1, store.get()));
    expect(relisted.size() == map_count && std::count_if(relisted.begin(), relisted.end(), [](const auto& map) { return map.pending; })
            == static_cast<std::ptrdiff_t>(map_count - 1),
        "the next list serves the stored entry and keeps the others pending");
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
}

// #3776 L3: a setup selection over a land map yields land options; a space map keeps its rows as chosen.
void setup_domain_contract() {
    skirmish::SetupMap map;
    map.path = "data/art/maps/_mp_land_example.ted";
    map.name = "Example";
    map.metadata.capacity = 9;
    map.metadata.new_markers = true;
    map.metadata.start_positions = std::vector<assets::Vec2f>(3);
    map.teams = {{0, {"Rebel", "Empire"}}, {1, {"Rebel", "Empire"}}};
    skirmish::SetupSelection selection;
    selection.map = map.path;
    selection.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}}};
    selection.slots[1].difficulty = AiLevel::hard;
    const std::vector<skirmish::SetupMap> space_maps{map};
    const auto space = take(skirmish::setup_options(selection, space_maps));
    expect(space.domain == BattleDomain::space && !space.slots->at(1).human && space.slots->at(1).difficulty == AiLevel::hard,
        "a space map keeps the domain space and its AI row");
    map.domain = BattleDomain::land;
    const std::vector<skirmish::SetupMap> land_maps{map};
    const auto land = take(skirmish::setup_options(selection, land_maps));
    expect(land.domain == BattleDomain::land && land.slots->at(0).human && land.slots->at(1).human
            && land.slots->at(1).difficulty == AiLevel{},
        "a land map yields the land domain with no AI rows");
    {
        // An entry that is not read yet shows one team per start of its header, open to every playable faction, and never starts.
        auto unread = map;
        unread.pending = true;
        unread.teams.clear();
        const std::vector<skirmish::SetupFaction> factions{{"Rebel", {}, {}, false}, {"Empire", {}, {}, false}};
        skirmish::provisional_land_teams(unread, factions);
        expect(unread.teams.size() == 3 && unread.teams[2].team == 2
                && unread.teams[2].factions == std::vector<std::string>{"Rebel", "Empire"},
            "an unread land map offers its header's starts to every playable faction");
        expect(!skirmish::setup_options(selection, std::vector<skirmish::SetupMap>{unread}), "an unread land map cannot start");
        unread.pending = false;
        expect(skirmish::setup_options(selection, std::vector<skirmish::SetupMap>{unread}).has_value(), "once read it can");
    }
    skirmish::FixtureOptions untouched;
    expect(untouched.domain == BattleDomain::space, "options default to the space domain");
    expect(skirmish::land_skirmish_enabled == (EAWR_LAND_SKIRMISH != 0), "the flag header follows the build option");
    expect(!skirmish::land_session_allowed(false, false), "release refuses standalone live land sessions");
    expect(skirmish::land_session_allowed(false, true), "kits allow standalone land sessions");
    expect(skirmish::land_session_allowed(true, false), "borrowed campaign policy is unchanged");
}

// LR4-15..17, WBP-25/26/44..46. The parent is absent from the pad closure.
// The sibling processor and the other domain's extractor are both loaded.
// WLEN-21: the Weatherproof card is for sale only in a battle whose own environment record has a weather.
void weatherproof_card(skirmish::Fixture fixture, skirmish::LandStartInputs inputs, const skirmish::LandContentInputs& gates) {
    using skirmish::type_id;
    auto& tables = inputs.pad_tables;
    tables.domain = BattleDomain::land;
    units::UnitType producer, card;
    producer.id = "Weather_Centre";
    producer.production.buildable = {{"Mod_Dawn", {"Weather_Card"}}};
    card.id = "Weather_Card";
    card.production.upgrade_object = card.production.weatherproof = true;
    card.production.production_queue = "Tactical_Upgrades";
    card.production.build_cost_multiplayer = whole(50); card.production.build_time_seconds = whole(1);
    card.inactive_abilities = {"Weatherproof_Ability Cover"};
    tables.units = {producer, card};

    assets::RawField scenario{0x29, 0, {}};
    for (const auto letter : std::string_view("RAIN")) scenario.bytes.push_back(static_cast<std::byte>(letter));
    scenario.bytes.push_back(std::byte{});
    assets::EnvironmentDescriptor clear_day, rain;
    clear_day.name = "Noon_Clear"; rain.name = "Noon_Rain"; rain.fields = {scenario};
    inputs.map.kind = assets::MapKind::land;
    inputs.map.environments = {clear_day, rain};
    LandWeatherPattern pattern;
    pattern.type = LandWeatherType::rain; pattern.intensity = whole(1); pattern.duration = whole(10);
    inputs.weather = {{"Rain", "", {pattern}}};
    inputs.weather_tables.accuracy[static_cast<std::size_t>(LandWeatherType::rain)]["DEFAULT"] = Fixed::from_ratio(1, 2).value();

    const auto offered = [&](const std::uint64_t seed, const bool sold, const char* message) {
        fixture.seed = seed;
        const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
        const auto* menu = built.content.economy.menu(type_id(producer.id), skirmish::faction_id("Mod_Dawn"));
        const auto* option = menu ? menu->find(type_id(card.id)) : nullptr;
        expect(option && option->available == sold && (option->disabled_reason == "This battle has no weather.") == !sold, message);
    };
    std::array<std::optional<std::uint64_t>, 2> seeds;
    for (std::uint64_t seed = 0; seed < 64; ++seed) seeds.at(land_start_light(seed, skirmish::land_lights(inputs.map))) = seed;
    expect(seeds[0] && seeds[1], "the seeds reach both records");
    if (!seeds[0] || !seeds[1]) return;
    offered(*seeds[0], false, "WLEN-21: a clear battle on a map that also has rain does not sell the card");
    offered(*seeds[1], true, "WLEN-21: the rainy battle on the same map sells the card");
    inputs.weather_tables = {};
    offered(*seeds[1], false, "WLEN-21: weather that changes nothing does not sell the card");
    inputs.map.environments = {clear_day};
    offered(*seeds[1], false, "WLEN-21: a map without weather does not sell the card");
}

// PU-06 (legacy #11881): a land battle of three teams binds the losing-team bonus of its pad tables, one of two teams does not.
void losing_team_bonus(skirmish::Fixture fixture, skirmish::LandStartInputs inputs, const skirmish::LandContentInputs& gates) {
    auto& tables = inputs.pad_tables;
    tables.domain = BattleDomain::land;
    units::UnitType mine;
    mine.id = "Bonus_Mine";
    mine.ground_structure = true;
    units::UnitType frame;
    frame.id = "Bonus_Frame";
    tables.units = {mine, frame};
    units::LandStaticObject depot;
    depot.id = "Bonus_Depot";
    depot.behaviors = {"SELECTABLE", "Dummy_Ground_Structure"};
    inputs.static_tables.land_static_objects.push_back(depot);
    inputs.map.lobby.start_positions = std::vector<assets::Vec2f>{{0, 0}, {1, 1}, {2, 2}};
    skirmish::MapPlacement spawn;
    spawn.record = 90; spawn.type = "Team_02_Spawn_Point_Marker"; spawn.marker = true;
    spawn.position = {whole(350), whole(350), {}}; spawn.orientation_degrees.emplace();
    inputs.common.placements.push_back(spawn);
    const auto build = [&](const std::uint32_t third_team, const Fixed bonus) {
        auto battle = fixture;
        const auto teammate = std::ranges::find(fixture.slots, third_team, &skirmish::LobbySlot::team);
        battle.slots.push_back({3, teammate == fixture.slots.end() ? "Mod_Dawn" : teammate->faction, third_team, true, {}});
        tables.constants.losing_team_bonus = bonus;
        return take(skirmish::build_land_start(battle, inputs, gates));
    };
    const auto quarter = Fixed::from_ratio(1, 4).value();
    const auto three = build(2, quarter);
    expect(three.content.economy.losing_team_bonus == quarter, "PU-06: three land teams bind the bonus");
    expect(!(three.start.identity == build(2, Fixed{}).start.identity), "PU-06: a land battle that pays the bonus names it in its identity");
    const auto& structures = three.content.economy.ground_structures;
    const auto named = [&](const char* id) { return std::binary_search(structures.begin(), structures.end(), skirmish::type_id(id)); };
    expect(named("Bonus_Mine") && named("Bonus_Depot") && !named("Bonus_Frame"),
        "PU-06: the types with the ground-structure role are bound, from pad and static tables");
    const auto two = build(1, quarter);
    expect(two.content.economy.ground_structures.empty(), "PU-06: a land battle without the bonus binds no structure types");
    expect(two.content.economy.losing_team_bonus == Fixed{}, "PU-06: two land teams bind no bonus");
    expect(two.start.identity == build(1, Fixed{}).start.identity, "PU-06: a land battle of two teams keeps its identity");
}

void income_research(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs,
    const skirmish::LandContentInputs& gates) {
    using skirmish::type_id;
    auto& tables = inputs.pad_tables;
    tables.domain = BattleDomain::land;
    units::UnitType mine;
    mine.id = "Mine_Final";
    mine.variant_chain = {mine.id, "Mine_Base"};
    units::IncomeStream stream;
    stream.base_value = whole(60); stream.interval_seconds = whole(1);
    stream.split_with_allies = stream.full_amount_to_everyone = true;
    mine.production.income.push_back(stream);
    auto processor = mine;
    processor.id = "Processor"; processor.variant_chain.front() = processor.id;
    auto extractor = mine;
    extractor.id = "Extractor"; extractor.variant_chain = {extractor.id};
    tables.units = {processor, extractor};
    mine.production.buildable = {{"Mod_Dawn", {}}};
    const auto add = [&](units::UnitType card, const std::string& id) {
        card.id = id;
        mine.production.buildable.front().types.push_back(id);
        tables.units.push_back(std::move(card));
    };
    units::UnitType first;
    first.production.upgrade_object = true;
    first.production.production_queue = "Tactical_Upgrades";
    first.production.build_cost_multiplayer = whole(50); first.production.build_time_seconds = whole(1);
    first.production.current_allies = 1;
    units::IncomeBonus bonus;
    bonus.name = "Yield"; bonus.target_source = "mine_BASE"; bonus.all_allied_sources = true;
    bonus.multiplier = Fixed::from_ratio(3, 2).value(); bonus.stacking_category = 7;
    first.production.income_bonuses.push_back(bonus);
    first.inactive_abilities = {"Income_Stream_Mod_Ability Yield"};
    first.production.next_upgrade = "Second";
    add(first, "First");
    auto second = first;
    second.production.next_upgrade.clear();
    second.production.removes_previous = "First"; second.production.prerequisites = {"First"};
    second.production.income_bonuses.front().name = "Renamed";
    add(second, "Unchanged");
    second.production.income_bonuses.front().multiplier = whole(2);
    add(second, "Second");
    auto dual = first;
    dual.production.next_upgrade.clear();
    dual.production.income_bonuses.front().target_source = extractor.id;
    add(dual, "WrongSource");
    bonus.target_source = mine.id; bonus.name = "Ground"; bonus.all_allied_sources = false;
    dual.production.income_bonuses.push_back(bonus);
    dual.inactive_abilities.push_back("Income_Stream_Mod_Ability Ground");
    add(dual, "Dual");
    auto reversed = dual;
    std::reverse(reversed.production.income_bonuses.begin(), reversed.production.income_bonuses.end());
    std::reverse(reversed.inactive_abilities.begin(), reversed.inactive_abilities.end());
    add(reversed, "GroundFirst");
    reversed.production.income_bonuses.back().target_source = "Mine_Base";
    add(reversed, "TwoMatches");
    dual.production.income_bonuses.back().activation_style = "Space_Automatic";
    add(dual, "WrongMode");
    // Both concrete sellers match the same parent selector. Neither may
    // obtain a profile targeting whichever seller happened to load first.
    add(first, "TwoSellers");
    tables.units.front().production.buildable = {{"Mod_Dawn", {"TwoSellers"}}};
    auto inert = first;
    inert.production.income_bonuses.front().multiplier = whole(1);
    add(inert, "Neutral");
    inert = first;
    inert.inactive_abilities.push_back("Bounty_On_Faction_Ability Salvage");
    add(inert, "Partial");
    inert.production.income_bonuses.clear();
    inert.inactive_abilities.erase(inert.inactive_abilities.begin());
    add(inert, "Salvage");
    tables.units.push_back(mine);
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    const auto& rules = built.content.economy;
    const auto source = type_id(mine.id);
    const auto faction = skirmish::faction_id("Mod_Dawn");
    const auto* menu = rules.menu(source, faction);
    expect(menu && menu->station_producer, "a completed producer has a research menu");
    if (!menu) return;
    for (const auto* id : {"First", "Second", "Dual", "GroundFirst"}) {
        const auto* option = menu->find(type_id(id));
        const auto* profile = rules.upgrade(type_id(id));
        expect(option && option->available && option->queue == BuildQueue::upgrades && option->build_frames == 30
            && profile && profile->income_modifiers.size() == 1 && profile->income_modifiers.front().target_source == source,
            "only a resolved producer stream can justify a paid land upgrade");
        if (!option || !option->available || !profile || profile->income_modifiers.size() != 1) return;
        const auto& modifier = profile->income_modifiers.front();
        const bool owner_only = std::string_view(id) == "Dual" || std::string_view(id) == "GroundFirst";
        expect(modifier.stacking_category == 7 && modifier.all_allies == !owner_only && (!owner_only || modifier.name == "ground"),
            "the matching handler supplies its own scope, category and lock name");
    }
    expect(rules.upgrade(type_id("Dual"))->income_modifiers == rules.upgrade(type_id("GroundFirst"))->income_modifiers,
        "the matching handler resolves identically in either order");
    const auto* sibling = rules.menu(type_id(processor.id), faction);
    const auto* ambiguous = sibling ? sibling->find(type_id("TwoSellers")) : nullptr;
    expect(ambiguous && !ambiguous->available && !ambiguous->disabled_reason.empty()
        && !rules.upgrade(type_id("TwoSellers")), "ambiguous income research also stays disabled at the other seller");
    for (const auto* id : {"Unchanged", "WrongSource", "WrongMode", "TwoMatches", "TwoSellers", "Neutral", "Partial", "Salvage"}) {
        const auto* option = menu->find(type_id(id));
        PlayerEconomy ledger; ledger.player = 1; ledger.credits = whole(100);
        EconomyPlayer player; player.player = 1;
        expect(option && !option->available && !option->disabled_reason.empty()
            && queue_build(ledger, player, rules, *option, 1, 0) == RejectReason::cannot_produce
            && ledger.credits == whole(100) && ledger.queues[1].empty(), "an inert card cannot charge the buyer");
    }

    // Two allied mines, one enemy mine, a sibling processor and an enemy
    // occupier. A synthetic capturable source exercises FD-42 separately
    // from stock occupied pads, whose constructed child locks capture.
    TacticalSetup setup;
    setup.domain = BattleDomain::land; setup.seed = 13; setup.content_identity = built.start.setup.content_identity;
    setup.players = {{1, 1, faction, player_flag_commandable}, {2, 1, 2, player_flag_commandable},
        {3, 2, faction, player_flag_commandable}, {4, 3, 4, 0}};
    TacticalContent content;
    content.domain = BattleDomain::land; content.land_terrain = built.content.land_terrain;
    content.land.clear_bit = built.content.land.clear_bit; content.land.contacts = built.content.land.contacts;
    const auto guard = type_id("Occupier");
    content.land.point_objects = {source, type_id(processor.id), guard};
    std::sort(content.land.point_objects.begin(), content.land.point_objects.end());
    const auto place = [&](const TypeId type, const PlayerId owner, const std::int64_t x) {
        UnitState unit; unit.entity_id = setup.units.size() + 1; unit.type_id = type; unit.owner = owner;
        unit.position = {whole(x), whole(120), {}};
        setup.units.push_back(unit);
    };
    place(source, 1, 100); place(source, 2, 300); place(source, 3, 500);
    place(type_id(processor.id), 1, 700); place(guard, 3, 310);
    auto& economy = content.economy;
    economy = rules;
    economy.players = {{1, whole(500), 0}, {2, whole(500), 0}, {3, whole(500), 0}};
    economy.players[1].ai = true; economy.players[1].credit_multiplier = Fixed::from_ratio(1, 2).value();
    economy.pads = {};
    const auto run = [&](const sim::PartitionExecutor& executor, bool restore, bool capture) {
        auto session = take(TacticalSession::create(setup, content));
        const auto submit = [&](const PlayerCommand& command) {
            if (auto result = session.submit(command); !result) throw std::runtime_error(result.error().message);
        };
        submit({{0, 1, 1}, {1}, BuyPayload{type_id("First")}});
        submit({{1, 1, 2}, {}, CancelPayload{1, 0}});
        submit({{2, 1, 3}, {1}, BuyPayload{type_id("First")}});
        submit({{3, 1, 4}, {1}, BuyPayload{type_id("Second")}}); // queued prerequisite
        submit({{34, 1, 5}, {1}, BuyPayload{type_id("Second")}});
        submit({{65, 1, 6}, {1}, BuyPayload{type_id("First")}}); // already superseded
        const auto identities = checkpoint::tactical_identities(setup.content_identity);
        for (int tick = 0; tick <= 66; ++tick) {
            const auto ledgers = session.ledgers();
            const std::array before{ledgers[0].credits.raw(), ledgers[1].credits.raw(), ledgers[2].credits.raw()};
            take(session.step(executor));
            const auto after = session.ledgers();
            const int yield = tick <= 32 ? 2 : tick <= 64 ? 3 : 4;
            const int team = 2 + yield * (capture && tick >= 35 ? 1 : 2);
            const int debit = tick == 1 ? -50 : tick == 0 || tick == 2 || tick == 34 ? 50 : 0;
            expect(after[0].credits.raw() - before[0] == whole(team - debit).raw()
                && after[1].credits.raw() - before[1] == whole(team).raw() / 2
                && after[2].credits.raw() - before[2] == whole(capture && tick >= 39 ? 4 : 2).raw(),
                "income precedes queue completion, scales per recipient and never follows a hostile capture");
            if (tick >= 32) {
                const auto& held = after[0].completed;
                const std::vector<sim::EntityId> attached = capture && tick >= 35
                    ? std::vector<sim::EntityId>{1} : std::vector<sim::EntityId>{1, 2};
                expect(held.size() == 1 && held.front().type == type_id(tick < 64 ? "First" : "Second")
                    && held.front().income_modifiers.size() == 1 && held.front().income_modifiers.front().attached == attached,
                    "the surviving tier attaches exactly once to each eligible source");
            } else expect(after[0].completed.empty(), "pending and cancelled upgrades pay nothing");
            if (restore && (tick == 6 || tick == 32 || tick == 65)) {
                const auto bytes = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                    checkpoint::default_seats(setup), identities));
                auto loaded = take(checkpoint::load_tactical_checkpoint(bytes, identities,
                    [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, content); }, executor));
                expect(loaded.work.resimulated_ticks == 0 && loaded.session.canonical_state_bytes() == session.canonical_state_bytes(),
                    "land income queue, attachments and deadlines restore without resimulation");
                session = std::move(loaded.session);
            }
        }
        return session.canonical_state_bytes();
    };
    const sim::InlineExecutor serial;
    const auto reference = run(serial, false, false);
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter parallel(workers);
        expect(run(parallel, true, false) == reference, "direct reload preserves land income at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reverse(workers);
        expect(run(reverse, true, false) == reference, "reverse partitions preserve land income");
    }
    {
        auto exact = take(TacticalSession::create(setup, content));
        expect(exact.submit({{0, 1, 1}, {1}, BuyPayload{type_id("Dual")}}).has_value(), "submit owner-only yield");
        for (int frame = 0; frame <= 30; ++frame) take(exact.step(serial));
        const auto held = exact.ledgers()[0].completed;
        expect(held.size() == 1 && held.front().income_modifiers.size() == 1
            && held.front().income_modifiers.front().attached == std::vector<sim::EntityId>{1},
            "an exact-owner modifier excludes the allied mine and every unrelated source");
        const auto prior = exact.ledgers()[1].credits.raw();
        take(exact.step(serial));
        expect(exact.ledgers()[1].credits.raw() - prior == whole(7).raw() / 2,
            "an owner-only source modifier preserves the stream's full allied payment before difficulty");
    }
    economy.pads.neutral = 4;
    economy.pads.capture = {{source, whole(20), {}, {faction}, true, false, false}};
    content.land.reinforcement.multiplayer = false;
    content.land.reinforcement.capture_countdown_frames = 35;
    run(serial, false, true);
}

// Exercise the start's actual production, recipient and ability tables. The
// three projects share category 3 but reduce different ledgers (WBR-02, WHE-55).
void research_deadlines(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs,
    const skirmish::LandStartBindings& bindings, TypeId team, TypeId member) {
    using skirmish::type_id;
    inputs.common.match_defaults.credits = whole(1000);
    auto& rows = inputs.pad_tables.units;
    const auto lab = std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.id == "Lab"; });
    lab->production.buildable.front().types.insert(lab->production.buildable.front().types.end(),
        {"Quick", "Mixed_Clocks"});
    auto mixed = *std::find_if(rows.begin(), rows.end(), [](const auto& row) { return row.id == "Recharge_I"; });
    mixed.id = "Mixed_Clocks";
    mixed.inactive_abilities.push_back("Battlefield_Modifier_Ability Quick");
    units::BattlefieldBonus effect;
    effect.category = 3; effect.all_allies = true; effect.capture_delta = take(Fixed::from_ratio(-1, 2));
    mixed.production.battlefield_bonuses.push_back(effect);
    rows.push_back(mixed);
    mixed.id = "Quick";
    mixed.inactive_abilities.erase(mixed.inactive_abilities.begin());
    mixed.production.combat_bonuses.clear();
    mixed.special_abilities.clear();
    rows.push_back(mixed);

    skirmish::MapPlacement seller;
    seller.record = 20; seller.type = "Team_00_Lab_Marker"; seller.marker = true;
    seller.marker_for = {{"Lab", "Mod_Dawn"}};
    seller.position = {whole(300), whole(300), {}}; seller.orientation_degrees.emplace();
    inputs.common.placements.push_back(seller);
    skirmish::MapPlacement target;
    target.record = 21; target.type = "Survey"; target.owner_index = 2;
    target.position = {whole(150), whole(570), {}}; target.orientation_degrees.emplace();
    inputs.common.placements.push_back(target);
    for (const auto* name : {"Lab", "Survey"}) {
        units::LandStaticObject point;
        point.id = name; point.capture_point = point.reinforcement_point = true;
        point.affiliation = "Mod_Dawn"; point.capture_radius = whole(200); point.capture_seconds = whole(10);
        inputs.static_tables.land_static_objects.push_back(point);
    }
    const auto built = take(skirmish::build_land_start(fixture, inputs, bindings));
    const auto& economy = built.content.economy;
    const auto* menu = economy.menu(type_id("Lab"), skirmish::faction_id("Mod_Dawn"));
    for (const auto* name : {"Quick", "Recharge_I", "Recharge_II", "Mixed_Clocks"}) {
        const auto* option = menu ? menu->find(type_id(name)) : nullptr;
        const bool admitted = type_id(name) != type_id("Mixed_Clocks");
        expect(option && option->available == admitted && option->disabled_reason.empty() == admitted
            && (economy.upgrade(option->type) != nullptr) == admitted, name);
    }
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    const auto find = [&](TypeId type) {
        for (const auto& unit : built.start.setup.units) if (unit.type_id == type) return unit.entity_id;
        throw std::runtime_error("missing research fixture root");
    };
    const auto station = find(type_id("Lab")), point = find(type_id("Survey")), squad = find(team);
    {
        const auto* post = economy.pads.point(type_id("Survey"));
        testing::require(post && post->ownership_sticks, "WHZ-43: reinforcement behaviour alone retains control");
        const auto claimant = skirmish::faction_id("Mod_Dawn");
        const std::array<Player, 2> players{{{1, 1, claimant, 0}, {2, 2, claimant, 0}}};
        const std::array<CaptureCandidate, 2> troops{{{{101, 1, {}}, member}, {{102, 2, {}}, member}}};
        PadState state{};
        auto owner = economy.pads.neutral;
        const auto hold = [&](std::span<const CaptureCandidate> near) {
            // One ten-second transition at the four-frame service cadence.
            for (std::uint64_t frame = 0; frame < 10 * logical_frames_per_second; frame += 4)
                owner = service_capture(*post, state, owner, economy.pads.neutral, players, near, economy.pads, point, {});
        };
        hold(std::span{troops}.first(1));
        expect(owner == 1, "infantry takes the post");
        hold({});
        expect(owner == 1 && state.progress == Fixed{}, "an empty reinforcement point stays owned");
        hold(troops);
        expect(owner == economy.pads.neutral, "WHZ-42: opposing infantry neutralises a contested post");
        hold(std::span{troops}.last(1));
        expect(owner == 2, "the challenger can claim the neutral post alone");
    }
    const auto soldier = session.land_movement()->members().front().object;
    expect(session.unit_state(squad)->owner == 1 && session.unit_state(soldier)->owner == 1
        && session.unit_state(soldier)->type_id == member, "bound team and physical member have separate live identities");
    const sim::InlineExecutor serial;
    const auto until = [&](std::uint64_t completed) {
        while (session.completed_tick() < completed) take(session.step(serial));
    };
    std::uint64_t sequence = 0;
    const auto order = [&](sim::EntityId actor, auto payload) {
        const auto submitted = session.submit({{session.completed_tick(), 1, ++sequence}, {actor}, payload});
        if (!submitted) throw std::runtime_error(submitted.error().message);
    };
    const auto switches = [&](AbilityAction action) {
        order(squad, AbilityPayload{AbilityKind::sprint, action});
        order(squad, AbilityPayload{AbilityKind::spread_out, action});
    };
    const auto slot = [&](sim::EntityId actor) { return session.ability_state(actor).value().slots.at(0); };
    order(station, BuyPayload{type_id("Mixed_Clocks")});
    until(1);
    expect(session.ledgers().front().credits == whole(1000) && session.ledgers().front().queues[1].empty(),
        "a mixed capture and recharge card cannot charge or reserve the queue");
    order(station, BuyPayload{type_id("Quick")});
    until(32);
    order(station, BuyPayload{type_id("Recharge_I")});
    until(63);
    switches(AbilityAction::activate);
    until(64);
    expect(slot(soldier).expires_tick == 93 && slot(squad).expires_tick == 93, "both switches have real expirations");
    order(station, BuyPayload{type_id("Recharge_II")});
    until(95);
    expect(session.ledgers().front().credits == whole(700) && session.ledgers().front().completed.size() == 2,
        "both effects charge once per tier and the widening tier replaces I");
    expect(slot(soldier).ready_tick == 115 && slot(squad).ready_tick == 153,
        "tier I reaches the member only at expiry and II cannot shorten an outstanding deadline");
    until(152);
    order(squad, AbilityPayload{AbilityKind::spread_out, AbilityAction::activate});
    until(153);
    expect(!slot(squad).active, "the team cannot activate one tick before its deadline");
    switches(AbilityAction::activate);
    until(167);
    expect(slot(squad).started_tick == 153 && slot(soldier).started_tick == 153
        && session.unit_state(point)->owner == economy.pads.neutral, "the deadline itself admits both switches");
    until(168);
    // Eight base services through frame 32, then 34 double steps. Recharge
    // shares the category number but never competes for the capture rate.
    expect(session.unit_state(point)->owner == 1, "the independent capture effect persists through both purchases");
    switches(AbilityAction::deactivate);
    until(169);
    expect(slot(soldier).ready_tick == 179 && slot(squad).ready_tick == 194,
        "half of the reduced 22 and 51 frames rounds to 11 and 26 on early switch-off");
    until(194);
    switches(AbilityAction::activate);
    until(195);
    expect(slot(soldier).expires_tick == 224 && slot(squad).expires_tick == 224,
        "both switches restart with the widening tier already held");
    until(225);
    expect(slot(soldier).ready_tick == 246 && slot(squad).ready_tick == 275,
        "natural expiry applies the held reduction to both member and team deadlines");
}

// A team name need not exist in the unit table. Its root and physical
// members have independent trackers, even when every member has the same type.
void research_bindings(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs, units::UnitTables tables) {
    auto& company = tables.land_companies.front();
    company.team_type = "Aurora_Team";
    company.team_categories = {"Command"};
    units::Ability spread;
    spread.type = "SPREAD_OUT"; spread.expiration_seconds = whole(1); spread.recharge_seconds = whole(2);
    company.team_abilities = {spread};
    const auto member = company.members.front().type;
    const auto body = skirmish::type_id(member);
    const auto root = skirmish::type_id(company.id);
    units::UnitType soldier; soldier.id = member; soldier.category_mask = {"Foot"};
    auto sprint = spread;
    sprint.type = "SPRINT"; sprint.recharge_seconds = take(Fixed::from_decimal("0.864"));
    soldier.abilities = {sprint};
    soldier.influences_capture = soldier.living_projectile_collision = true;
    tables.units.push_back(soldier);
    inputs.common.tables = &tables;
    auto& pads = inputs.pad_tables;
    pads.domain = BattleDomain::land;
    pads.land_companies.push_back(company);
    units::UnitType lab; lab.id = "Lab"; lab.production.buildable = {{"Mod_Dawn", {}}};
    const auto add = [&](const char* id, std::vector<std::string> targets, bool damage = false) {
        units::UnitType row; row.id = id;
        auto& p = row.production;
        p.upgrade_object = true; p.build_cost_multiplayer = whole(100);
        p.production_queue = "Tactical_Upgrades"; p.build_time_seconds = whole(1);
        units::CombatBonus bonus; bonus.types = std::move(targets);
        bonus.percentages[5] = Fixed::from_ratio(1, 4).value();
        if (damage) bonus.percentages[1] = bonus.percentages[5];
        p.combat_bonuses.push_back(bonus);
        row.inactive_abilities = {"Combat_Bonus_Ability Mobility"};
        SpecialAbilityProfile handler; handler.kind = SpecialAbilityKind::combat_bonus;
        handler.style = SpecialActivationStyle::ground_automatic;
        row.special_abilities.push_back(handler);
        lab.production.buildable.front().types.push_back(id);
        pads.units.push_back(std::move(row));
    };
    add("Team_Only", {"aurora_team"});
    add("Member_Only", {member});
    add("Both", {member, company.team_type, member});
    add("Mixed", {member, company.team_type}, true);
    add("Other", {"Unrelated_Team"});
    add("Redundant", {company.team_type, member});
    pads.units.back().production.removes_previous = "Both";
    pads.units.back().production.prerequisites = {"Both"};
    for (const bool second : {false, true}) {
        add(second ? "Recharge_II" : "Recharge_I", {});
        auto& costs = pads.units.back().production;
        auto& bonus = costs.combat_bonuses.front();
        bonus.percentages = {};
        bonus.ability_recharge = take(Fixed::from_decimal("-0.15"));
        bonus.stacking_category = 3;
        costs.current_allies = 1;
        bonus.categories = {"foot"};
        if (second) {
            bonus.categories.push_back("Command");
            costs.removes_previous = "Recharge_I"; costs.prerequisites = {"Recharge_I"};
        }
    }
    pads.units.push_back(lab);
    auto bound = explicit_bindings(tables);
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; bound.durability.damage = damage;
    DurabilityProfile health; health.type_id = body; health.max_hull = whole(4);
    health.allow_diminishing_firepower = false; bound.durability.profiles.push_back(health);
    const auto check = [&](const skirmish::LandStart& start, const char* name, std::vector<TypeId> ids) {
        std::sort(ids.begin(), ids.end());
        const auto& rules = start.content.economy;
        const auto* menu = rules.menu(skirmish::type_id(lab.id), skirmish::faction_id("Mod_Dawn"));
        const auto* option = menu ? menu->find(skirmish::type_id(name)) : nullptr;
        const auto* upgrade = rules.upgrade(skirmish::type_id(name));
        expect(option && option->available == !ids.empty() && option->disabled_reason.empty() == option->available
            && upgrade && upgrade->bonuses.size() == 1 && upgrade->bonuses.front().applicable == ids, name);
    };
    const auto moving = take(skirmish::build_land_start(fixture, inputs, bound));
    {   // #10877/LR13-12: the binding derives clearance and its water base from the loaded value.
        // Match start ignores only those two fields; any other difference still refuses the company.
        auto lifted = bound;
        auto& carried = lifted.land.companies.front().company;
        expect(!carried.locomotion.empty() && !carried.members.empty(), "the start company has a member locomotion row");
        if (!carried.locomotion.empty() && !carried.members.empty()) {
            carried.locomotion.front().clearance = whole(31);
            carried.locomotion.front().clearance_from_water = true;
            expect(static_cast<bool>(skirmish::build_land_start(fixture, inputs, lifted)),
                "a derived walk clearance over water still matches its loaded company at match start");
            carried.members.front().locomotor = "Changed_Locomotor";
            expect(!skirmish::build_land_start(fixture, inputs, lifted),
                "any other company difference is still refused at match start");
        }
    }
    check(moving, "Recharge_I", {});
    check(moving, "Recharge_II", {});
    auto timed = bound;
    timed.abilities = take(units::land_ability_table(tables));
    const auto* effective = timed.abilities.find(body);
    expect(effective && effective->abilities.size() == 1 && effective->abilities.front().recharge_frames == 25
        && land_recharge_frames(effective->abilities.front(), take(Fixed::from_decimal("-0.15"))) == 22,
        "land table retains authored fractional frames for WAB-11");
    AbilityProfile recharge_edge;
    recharge_edge.recharge_frames = 300;
    recharge_edge.land_recharge_seconds = whole(10);
    expect(land_recharge_frames(recharge_edge, take(Fixed::from_decimal("-0.3"))) == 210,
        "TC-05: the land bonus rounds scaled seconds before truncating frames");
    check(take(skirmish::build_land_start(fixture, inputs, timed)), "Recharge_I", {}); // no registered effects
    timed.land.ability_effects = make_land_ability_effects();
    const auto enabled = take(skirmish::build_land_start(fixture, inputs, timed));
    check(enabled, "Recharge_I", {body});
    check(enabled, "Recharge_II", {body, root});
    research_deadlines(fixture, inputs, timed, root, body);
    expect(enabled.start.setup.content_identity != moving.start.setup.content_identity,
        "usable recharge recipients change effective identity");
    auto enemy_only = inputs;
    enemy_only.factions.front().forces.clear();
    const auto refused = [&](const skirmish::LandStart& start, const char* name) {
        const auto* seller = start.content.economy.menu(skirmish::type_id(lab.id), skirmish::faction_id("Mod_Dawn"));
        const auto* option = seller ? seller->find(skirmish::type_id(name)) : nullptr;
        expect(option && !option->available && !option->disabled_reason.empty(), name);
    };
    refused(take(skirmish::build_land_start(fixture, enemy_only, timed)), "Recharge_I");
    for (auto& profile : timed.abilities.profiles) if (profile.type_id == root)
        profile.abilities.front().kind = AbilityKind::sprint; // delegated, never switches on the root
    const auto redundant_tier = take(skirmish::build_land_start(fixture, inputs, timed));
    check(redundant_tier, "Recharge_I", {body});
    refused(redundant_tier, "Recharge_II");
    for (auto& profile : timed.abilities.profiles) if (profile.type_id == body)
        profile.abilities.front().expiration_frames = 0; // indefinite modal never recharges
    check(take(skirmish::build_land_start(fixture, inputs, timed)), "Recharge_I", {});
    check(moving, "Team_Only", {root});
    check(moving, "Member_Only", {body});
    check(moving, "Both", {root, body});
    check(moving, "Mixed", {}); // no weapon
    check(moving, "Other", {});
    const auto* menu = moving.content.economy.menu(skirmish::type_id(lab.id), skirmish::faction_id("Mod_Dawn"));
    const auto* redundant = menu ? menu->find(skirmish::type_id("Redundant")) : nullptr;
    expect(redundant && !redundant->available && !redundant->disabled_reason.empty(),
        "a replacement tier with the same resolved speed and targets cannot charge again");
    auto armed = bound;
    CombatProfile gun;
    gun.type_id = body; gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
    gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
    WeaponProfile weapon;
    weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
    weapon.pulse_count = 1;
    ShotProfile shot; shot.damage = whole(4); shot.speed = whole(4); shot.max_travel = whole(500);
    weapon.shot = shot; gun.weapons.push_back(weapon); armed.combat.profiles.push_back(gun);
    armed.combat.footprints.push_back({body, whole(2), whole(2), whole(2)});
    check(take(skirmish::build_land_start(fixture, inputs, armed)), "Mixed", {body});
    {
        auto deployable = armed;
        UnitAbilityProfile actor;
        actor.type_id = body;
        auto& slot = actor.abilities.emplace_back();
        slot.kind = AbilityKind::deploy;
        slot.team = ability_kind_flags(slot.kind).team;
        deployable.abilities.profiles.push_back(actor);
        const auto unmounted = take(skirmish::build_land_start(fixture, inputs, deployable));
        const auto& closed = unmounted.content.land.fire_deployments.at(body);
        expect(!closed.clocks && !closed.body.mobile && !closed.body.deployed && closed.mounts.empty(),
            "LC-31: an armed squad without assets or explicit permissions stays closed");
        auto& policy = deployable.land.fire_deployments[body];
        policy.body = {true, false};
        policy.clocks = LandFireDeployment::Clocks{{10, whole(15), 6, 8}, {1, whole(15), 0, 0}, whole(2)};
        const auto short_exit = take(skirmish::build_land_start(fixture, inputs, deployable));
        policy.clocks->undeploy = policy.clocks->deploy;
        deployable.abilities.profiles.front().abilities.front().expiration_frames = 10;
        const auto long_exit = take(skirmish::build_land_start(fixture, inputs, deployable));
        for (const auto* start : {&short_exit, &long_exit}) {
            const auto& fire = start->content.land.fire_deployments.at(body);
            expect(!fire.clocks && fire.body.mobile && !fire.body.deployed,
                "LC-31: unsupported clocks leave the mobile permissions in the start");
        }
        policy.clocks.reset();
        expect(take(skirmish::build_land_start(fixture, inputs, deployable)).start.setup.content_identity
                == long_exit.start.setup.content_identity,
            "LC-31: a discarded phase clock does not affect the start digest");
    }
    for (auto& row : armed.land.companies.front().members) row.locomotion.maximum_speed = {};
    check(take(skirmish::build_land_start(fixture, inputs, armed)), "Mixed", {});
    auto stopped = bound;
    stopped.land.companies.front().effective_team_max_speed = Fixed{};
    const auto stationary = take(skirmish::build_land_start(fixture, inputs, stopped));
    check(stationary, "Team_Only", {});
    check(stationary, "Both", {body});
    expect(stationary.start.setup.content_identity != moving.start.setup.content_identity,
        "effective team eligibility participates in research identity");
    for (auto& row : stopped.land.companies.front().members) row.locomotion.maximum_speed = {};
    check(take(skirmish::build_land_start(fixture, inputs, stopped)), "Both", {});
    bound.durability = {};
    check(take(skirmish::build_land_start(fixture, inputs, bound)), "Both", {});
    company.team_locomotor = "TEAM_LOCOMOTOR";
    auto generic = explicit_bindings(tables);
    generic.durability = moving.content.durability;
    const auto independent = take(skirmish::build_land_start(fixture, inputs, generic));
    check(independent, "Team_Only", {});
    check(independent, "Both", {body});
}

void domination_start(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs) {
    // A mod's control marker inherits both the land behaviour and the flag.
    const auto root = std::filesystem::temp_directory_path() /
        ("eawr-domination-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "XML");
    struct Cleanup { std::filesystem::path path; ~Cleanup() { testing::remove_temp_directory(path); } } cleanup{root};
    std::ofstream(root / "XML/GameObjectFiles.xml") << "<Game_Object_Files><File>points.xml</File></Game_Object_Files>";
    std::ofstream(root / "XML/points.xml") << R"xml(<Objects>
      <Marker Name="Signal">
        <LandBehavior>CAPTURE_POINT</LandBehavior>
        <Control_Point_Domination_Condition_Relevant>Yes</Control_Point_Domination_Condition_Relevant>
        <Capture_Point_Radius>100</Capture_Point_Radius>
        <Capture_Point_Transition_Time_Seconds>0</Capture_Point_Transition_Time_Seconds>
        <Affiliation>Mod_Dawn, Mod_Dusk</Affiliation>
      </Marker>
      <Marker Name="Hill"><Variant_Of_Existing_Type>Signal</Variant_Of_Existing_Type></Marker>
      <Marker Name="Off"><Variant_Of_Existing_Type>Signal</Variant_Of_Existing_Type>
        <Control_Point_Domination_Condition_Relevant>No</Control_Point_Domination_Condition_Relevant>
      </Marker>
      <Marker Name="Ordinary"><Behavior>CAPTURE_POINT</Behavior></Marker>
      <Marker Name="Sign"><Control_Point_Domination_Condition_Relevant>Yes</Control_Point_Domination_Condition_Relevant></Marker>
    </Objects>)xml";
    const std::array mounts{vfs::MountSpec{"synthetic", root, "data", {}}};
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    const std::array<std::string, 4> names{"Hill", "Off", "Ordinary", "Sign"};
    inputs.static_tables = units::load_land_static_tables(loaded.catalog, names);
    auto& rows = inputs.static_tables.land_static_objects;
    if (rows.size() != names.size()) throw std::runtime_error("missing LC-71 static types");
    expect(rows[0].capture_point && rows[0].domination_relevant && rows[1].capture_point && !rows[1].domination_relevant
        && rows[2].capture_point && !rows[2].domination_relevant && !rows[3].capture_point,
        "LC-71 resolves variant overrides and requires both CAPTURE_POINT and explicit relevance");
    auto tables = *inputs.common.tables;
    units::UnitType member;
    member.id = tables.land_companies.front().members.front().type;
    member.influences_capture = member.living_projectile_collision = true;
    tables.units.push_back(member);
    inputs.common.tables = &tables;
    inputs.common.match_defaults.free_starting_units = true;
    // Reuse the synthetic TED placements and lobby constants for loader coverage. Discovery reads
    // only the map kind and placements, so the map needs no terrain or playable company bindings.
    const auto discover = [&](std::string_view seconds) {
        const auto directory = root / "discovery";
        setup_map_golden::write_team_corpus(directory);
        {
            std::fstream ted(directory / "art/maps/team_contract.ted", std::ios::binary | std::ios::in | std::ios::out);
            ted.seekp(8 + 6 + 2); // root chunk header, version mini, kind mini header
            ted.put(static_cast<char>(assets::MapKind::land));
        }
        std::ofstream(directory / "xml/markers.xml") << R"xml(<Objects>
            <Marker Name="Team_00_Space_Station"><Is_Marker>yes</Is_Marker><LandBehavior>CAPTURE_POINT</LandBehavior>
              <Control_Point_Domination_Condition_Relevant>yes</Control_Point_Domination_Condition_Relevant></Marker>
            <Marker Name="Team_01_Space_Station"><Is_Marker>yes</Is_Marker><LandBehavior>CAPTURE_POINT</LandBehavior></Marker>
        </Objects>)xml";
        const auto path = directory / "xml/gameconstants.xml";
        std::ostringstream constants;
        constants << std::ifstream(path).rdbuf();
        const auto text = constants.str();
        std::ofstream(path) << text.substr(0, text.rfind("</GameConstants>"))
            << "<MP_Default_Land_Tactical_Win_Condition>SKIRMISH_CONTROL_POINT_DOMINATION</MP_Default_Land_Tactical_Win_Condition>"
            << "<Control_Point_Domination_Victory_Time_In_Secs>9</Control_Point_Domination_Victory_Time_In_Secs>"
            << "<Control_Point_Domination_Victory_Time_In_Secs>" << seconds << "</Control_Point_Domination_Victory_Time_In_Secs>"
            << "<Elevated_Vulnerability_Duration>0.25</Elevated_Vulnerability_Duration>"
            << "<Elevated_Vulnerability_Factor>-1.5f</Elevated_Vulnerability_Factor>"
            << "<Control_Point_Domination_Victory_Time_In_Secs>TBD</Control_Point_Domination_Victory_Time_In_Secs></GameConstants>";
        const std::array layers{vfs::MountSpec{"discovery", directory, "data", {}}};
        const auto fs = take(vfs::Vfs::mount(layers));
        const auto catalog = take(data::load_catalog(fs, data::Profile::foc));
        skirmish::Fixture map;
        map.map = "data/art/maps/team_contract.ted";
        const auto read = take(skirmish::read_land_start_inputs(map, fs, catalog.catalog, tables));
        const auto& discovered = read.static_tables.land_static_objects;
        expect(read.common.land_victory_condition == VictoryCondition::control_point_domination
            && discovered.size() == 1 && core::iequals(discovered.front().id, "Team_00_Space_Station")
            && discovered.front().domination_relevant && !discovered.front().reinforcement_point,
            "LC-71 the authored mode discovers only the relevant non-reinforcement control marker");
        expect(read.reinforcement_constants.vulnerability == Fixed::from_ratio(-3, 2).value()
            && read.reinforcement_constants.vulnerability_frames == 8,
            "LR5-22: the land factor and its duration, rounded to whole frames, are read");
        inputs.common.land_victory_condition = read.common.land_victory_condition;
        inputs.domination_seconds = read.domination_seconds;
    };
    discover("0.125");
    skirmish::MapPlacement marker;
    marker.marker = true; marker.element = "Marker"; marker.owner_index = 2;
    marker.position = {whole(150), whole(570), {}}; marker.orientation_degrees.emplace();
    marker.record = 20;
    for (const auto& name : names) {
        marker.type = name;
        inputs.common.placements.push_back(marker);
        ++marker.record;
    }
    const auto bindings = explicit_bindings(tables);
    const auto built = take(skirmish::build_land_start(fixture, inputs, bindings));
    const auto hill = skirmish::type_id("Hill");
    expect(built.content.victory.condition == VictoryCondition::control_point_domination
        && built.content.victory.starbase_types == std::vector<TypeId>{hill}
        && built.content.land.point_objects == std::vector<TypeId>{hill}
        && built.content.economy.pads.point(hill) && built.content.economy.pads.point(hill)->captures,
        "LC-71 the data-selected start admits the control marker through ordinary capture and victory");
    auto game = take(TacticalSession::create(built.start.setup, built.content));
    sim::InlineExecutor executor;
    for (int i = 0; i < 6; ++i) take(game.step(executor));
    expect(built.content.land.domination_services == 4 && !game.outcome(), "LC-71 3.75 rounds to four services");
    take(game.step(executor));
    expect(game.outcome() && game.outcome()->winner == 1 && game.outcome()->decided_tick == 6
        && game.outcome()->end_tick == 6 + victory_countdown_frames,
        "LC-71 only expiry starts the shared countdown");
    discover("0.14");
    const auto changed = take(skirmish::build_land_start(fixture, inputs, bindings));
    expect(changed.content.land.domination_services == 4 && changed.start.setup.content_identity != built.start.setup.content_identity
        && changed.start.identity.sha256 != built.start.identity.sha256, "LC-71 4.2 rounds down but authored times remain distinct");
    discover("2");
    expect(take(skirmish::build_land_start(fixture, inputs, bindings)).content.land.domination_services == 60,
        "LC-71 two seconds bind sixty services");
    discover("0");
    expect(take(skirmish::build_land_start(fixture, inputs, bindings)).content.land.domination_services == 0,
        "LC-71 zero remains zero");
    inputs.domination_seconds = Fixed::from_ratio(3, 4).value();
    expect(take(skirmish::build_land_start(fixture, inputs, bindings)).content.land.domination_services == 22,
        "LC-71 the project resolves exactly half a service to even");
    inputs.domination_seconds.reset();
    expect(!skirmish::build_land_start(fixture, inputs, bindings), "LC-71 never invent a missing domination time");
    auto override_fixture = fixture;
    override_fixture.victory_condition = VictoryCondition::enemy_hq_destroyed;
    const auto hq = take(skirmish::build_land_start(override_fixture, inputs, bindings));
    expect(hq.content.land.point_objects.empty() && hq.content.victory.starbase_types.empty(),
        "a HQ override leaves the control marker inactive");
    const auto digest = units::content_identity(inputs.static_tables);
    inputs.domination_seconds = Fixed::from_ratio(1, 8).value();
    rows.front().domination_relevant = false;
    const auto off = take(skirmish::build_land_start(fixture, inputs, bindings));
    expect(off.content.victory.starbase_types.empty() && units::content_identity(inputs.static_tables) != digest
        && off.start.setup.content_identity != built.start.setup.content_identity && off.start.identity.sha256 != built.start.identity.sha256,
        "LC-71 relevance participates in static, checkpoint and match agreement");
}

void scripted_placements(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs,
    const skirmish::LandContentInputs& gates) {
    auto& pads = inputs.pad_tables;
    pads.domain = BattleDomain::land;
    units::LandStaticObject source;
    source.id = "mod-prop"; source.lua_script = "Release";
    inputs.static_tables.land_static_objects.push_back(source);
    for (auto& placement : inputs.common.placements) if (placement.record == 13) placement.garrison_spawn = true;
    units::UnitType body;
    body.id = "Mod_Reward"; body.hull = whole(50); body.armor_type = "Armor_Test"; body.damage_type = "Damage_Test";
    body.reveal = true; body.fow_reveal_range = whole(130);
    body.production.build_cost_multiplayer = whole(50); body.production.build_time_seconds = whole(1);
    units::UnitType factory;
    factory.id = source.id; factory.lua_script = source.lua_script;
    factory.spawner.emplace().starting.push_back({body.id, 0, 3});
    factory.production.buildable = {{"Mod_Dawn", {body.id}}};
    pads.units = {body, factory};
    units::LandCompany reward;
    reward.id = "Mod_Reward_Root"; reward.direct_object = true;
    reward.members = {inputs.common.tables->land_companies.front().members.front()};
    reward.members.front().type = body.id; reward.members.front().create_team = false;
    reward.locomotion = {inputs.common.tables->land_companies.front().locomotion.front()};
    pads.land_companies.push_back(reward);
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    const auto& rows = built.content.land.starting_garrisons;
    expect(rows.size() == 1 && rows.front().type == skirmish::type_id(factory.id)
            && rows.front().company == skirmish::type_id(reward.id) && rows.front().count == 3,
        "a pad-only scripted placement binds its direct release alongside the faction companies");
    expect(built.content.sensors.size() == 1 && built.content.sensors.front().type_id == skirmish::type_id(body.id)
            && built.content.sensors.front().reveals && built.content.sensors.front().reveal_range == whole(130),
        "only the direct reward's physical member has a sensor");
    unsigned seen = 0;
    for (const auto& unit : built.start.units) if (unit.type == factory.id) {
        const auto live = std::find_if(built.start.setup.units.begin(), built.start.setup.units.end(),
            [&](const auto& row) { return row.entity_id == unit.state.entity_id; });
        expect(live != built.start.setup.units.end() && live->garrison_enabled == (unit.record == 13)
                && unit.state.garrison_enabled == live->garrison_enabled,
            "FL-13: the three scripted instances keep their individual map flags");
        ++seen;
    }
    expect(seen == 3, "the scripted placements survive the ownership filter and reach the start");
    const auto& menus = built.content.economy.menus;
    expect(menus.size() == 1 && menus.front().options.size() == 1 && menus.front().options.front().kind == BuildKind::unit
            && menus.front().options.front().type == skirmish::type_id(body.id) && !menus.front().options.front().available,
        "a script-only binding cannot enable an otherwise priced direct body on a production menu");
}

void builder_products(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs,
    skirmish::LandStartBindings bindings) {
    using skirmish::type_id;
    const auto member = type_id("Mod_Mobile");
    const auto dawn = skirmish::faction_id("Mod_Dawn");
    const auto dusk = skirmish::faction_id("Mod_Dusk");
    UnitAbilityProfile actor;
    actor.type_id = member;
    actor.abilities.emplace_back().kind = AbilityKind::deploy;
    actor.abilities.front().team = ability_kind_flags(AbilityKind::deploy).team;
    bindings.abilities.profiles.push_back(actor);
    auto& seller = bindings.deployed_sellers[member];
    seller.type = member;
    seller.rate = whole(2);
    seller.deploy = seller.undeploy = {10, whole(15), 6, 8};
    seller.blocking_radius = whole(3);
    seller.visible_when_empty = true;
    seller.child_persists = false;
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; bindings.durability.damage = damage;
    auto& profiles = bindings.durability.profiles;
    const auto body = [&](TypeId type) {
        DurabilityProfile health;
        health.type_id = type;
        health.max_hull = whole(100);
        health.allow_diminishing_firepower = false;
        profiles.push_back(health);
    };
    for (int i = 0; i < 9; ++i) {
        skirmish::LandDeployedSeller::Offer offer;
        offer.faction = dawn;
        offer.unfinished = type_id("Frame_" + std::to_string(i));
        offer.replacement = type_id("Tower_" + std::to_string(i));
        offer.credits = whole(40 + i);
        offer.seconds = whole(5 + i);
        offer.valid_terms = true;
        offer.requirements.lifetime_player = 3;
        offer.requirements.prerequisites = {type_id("Unlock")};
        if (i != 1) offer.sale = PadSaleProfile{offer.replacement, Fixed::from_ratio(1, 4).value()};
        seller.offers.push_back(offer);
        body(offer.unfinished);
        body(offer.replacement);
    }
    std::sort(profiles.begin(), profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    units::UnitType pad, site, final, mover;
    pad.id = "Shared_Pad"; pad.build_pad = true; pad.capture_radius = whole(10); pad.capture_seconds = whole(2);
    site.id = "Frame_0"; site.under_construction = true; site.constructed_type = "Tower_0";
    site.production.build_cost_multiplayer = whole(40); site.production.build_time_seconds = whole(5);
    pad.production.buildable = {{"Mod_Dawn", {site.id}}};
    final.id = site.constructed_type;
    mover.id = "Mod_Mobile"; mover.production.buildable = pad.production.buildable;
    inputs.pad_tables.domain = BattleDomain::land;
    inputs.pad_tables.units = {pad, site, final, mover};
    const auto build = [&] { return take(skirmish::build_land_start(fixture, inputs, bindings)); };
    const auto built = build();
    const auto& rules = built.content.economy;
    const auto* fixed = rules.menu(type_id(pad.id), dawn);
    const auto* ordinary = rules.menu(member, dawn);
    const auto frame = type_id(site.id);
    expect(!rules.pads.point(member) && !rules.pad_sale(type_id(final.id))
        && fixed && fixed->find(frame) && fixed->find(frame)->available
        && fixed->find(frame)->kind == BuildKind::structure && rules.pads.child(frame)
        && rules.pads.child(frame)->child_persists, "WBP-06: shared fixed menu survives the mobile member's offers");
    const auto* card = ordinary ? ordinary->find(frame) : nullptr;
    expect(card && !ordinary->station_producer && ordinary->options.size() == 9 && card->available
        && card->kind == BuildKind::structure && card->disabled_reason.empty()
        && card->price == seller.offers.front().credits && card->build_frames
            == static_cast<std::uint32_t>(seller.offers.front().seconds->trunc_to_integer()) * 30U,
        "WLAB-17: the member lists what it builds as pad cards, never as a station purchase");
    const auto& store = built.content.land.builder_sellers.at(member);
    expect(store.offers.size() == 9 && !store.find(dusk, frame) && !store.find(dawn, type_id(final.id)),
        "only the explicit faction and unfinished type select an offer");
    for (std::size_t i = 0; i < seller.offers.size(); ++i) {
        const auto& source = seller.offers[i];
        const auto* row = store.find(dawn, source.unfinished);
        expect(row && row == &store.offers.at(i) && row->product.constructed == source.replacement
            && row->product.price == source.credits && row->product.seconds == source.seconds->trunc_to_integer()
            && !row->product.child_persists && row->requirements == source.requirements && row->sale == source.sale,
            "WBP-11/15: each distinct mobile product retains its own terms in authored order");
    }
    const auto saved = seller;
    seller.offers.push_back(saved.offers.front());
    expect(build().start.setup.content_identity == built.start.setup.content_identity,
        "an exact repeat in the same faction adds no effective input");
    seller.offers.back().faction = dusk;
    seller.offers[1].replacement = saved.offers[0].replacement;
    const auto distinct = build();
    const auto& extra = distinct.content.land.builder_sellers.at(member);
    expect(distinct.content.economy.menu(member, dusk) && distinct.content.economy.menu(member, dusk)->find(frame),
        "a faction with no decoded company menu still gets its build card");
    expect(extra.offers.size() == 10 && extra.find(dusk, frame) && extra.find(dawn, frame)
        && extra.find(dawn, saved.offers[1].unfinished), "factions and distinct frames sharing a result remain separate");
    seller = saved;
    const auto changed = [&](auto change) {
        change(seller);
        const auto other = build();
        expect(other.start.setup.content_identity != built.start.setup.content_identity
            && other.start.identity.sha256 != built.start.identity.sha256, "effective mobile terms change both content and match identity");
        seller = saved;
    };
    changed([](auto& s) { s.blocking_radius = whole(4); });
    changed([](auto& s) { s.child_persists.reset(); });
    changed([](auto& s) { s.visible_when_empty = false; });
    changed([](auto& s) { s.offers[2].credits = whole(0); });
    changed([](auto& s) { s.offers[2].seconds = whole(8); });
    changed([](auto& s) { s.offers[2].requirements.current_allies = 0; });
    changed([](auto& s) { s.offers[2].requirements.prerequisites.clear(); });
    changed([](auto& s) { s.offers[2].sale->percentage = whole(1); });
    changed([](auto& s) { std::swap(s.offers[0], s.offers[1]); });
    seller.offers[0].credits = whole(1); // conflicts with shared profile
    seller.offers[1].replacement = type_id("Missing");
    seller.offers[2].credits.reset();
    seller.offers[3].seconds.reset();
    seller.offers[4].credits = whole(-1);
    seller.offers[5].seconds = Fixed{};
    seller.offers[6].faction = 0;
    seller.offers[7].valid_terms = false;
    seller.offers[8].credits = whole(std::int64_t{1} << 33);
    expect(build().content.land.builder_sellers.empty(), "out-of-range prices cannot bypass shared pad validation");
    seller.offers[8].credits = Fixed{};
    const auto filtered = build();
    const auto& left = filtered.content.land.builder_sellers.at(member);
    expect(left.offers.size() == 1 && left.find(dawn, saved.offers[8].unfinished)
        && left.offers.front().product.price == Fixed{}, "unresolved or malformed choices fail closed and explicit zero survives");
    seller = saved;
    seller.blocking_radius.reset();
    const auto missing = build();
    expect(missing.content.land.builder_sellers.empty() && missing.content.land.builders.contains(member),
        "missing blocking radius leaves the phase available without a purchase profile");
    seller = saved;
    bindings.abilities.profiles.front().abilities.front().expiration_frames = 10;
    const auto timed = build();
    const auto* retained = timed.content.abilities.find(member);
    expect(retained && retained->abilities.front().expiration_frames == 10 && timed.content.land.builders.empty()
        && timed.content.land.builder_sellers.empty(), "WLAB-17: timed DEPLOY retains its ordinary modal switch without builder interception");
}

void pad_prevention(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs,
    skirmish::LandStartBindings bindings) {
    using skirmish::type_id;
    auto& tables = inputs.pad_tables;
    tables.domain = BattleDomain::land;
    units::UnitType pad, site, final, factory;
    pad.id = "Mod_Pad"; pad.build_pad = true; pad.capture_radius = whole(10); pad.capture_seconds = whole(2);
    site.id = "Mod_Site"; site.under_construction = true; site.constructed_type = "Mod_Tower";
    site.production.build_cost_multiplayer = whole(10); site.production.build_time_seconds = whole(1);
    pad.production.buildable = {{"Mod_Dusk", {site.id}}, {"Mod_Dawn", {site.id}}};
    final.id = site.constructed_type;
    auto company = bindings.land.companies.front().company;
    company.production.build_cost_multiplayer = whole(10); company.production.build_time_seconds = whole(1);
    tables.land_companies.push_back(company);
    factory.id = "Mod_Factory"; factory.production.buildable = {{"Mod_Dawn", {company.id}}};
    factory.production.reinforcement_prevention_radius = whole(900);
    tables.units = {pad, site, final, factory};
    const auto tower = type_id(final.id);
    inputs.pad_prevention_radii.emplace(tower, whole(100));
    inputs.reinforcement_constants.use_points = false;
    inputs.reinforcement_constants.delay_frames = 10;
    inputs.reinforcement_constants.vulnerability = whole(-2);
    inputs.reinforcement_constants.vulnerability_frames = 90;
    inputs.reinforcement_constants.allow_fraction = Fixed::from_raw(Fixed::scale / 4);
    units::LandStaticObject other;
    other.id = "Mod_Other"; other.reinforcement_prevention_radius = whole(1);
    inputs.static_tables.land_static_objects.push_back(other);
    DamageRules damage;
    damage.shield_recharge_frames = 30; damage.damage_types = damage.armor_types = 1;
    damage.armor_mods = {whole(1)}; bindings.durability.damage = damage;
    for (auto id : {type_id(site.id), tower}) {
        DurabilityProfile health; health.type_id = id; health.max_hull = whole(50);
        health.allow_diminishing_firepower = false; bindings.durability.profiles.push_back(health);
    }
    auto& profiles = bindings.durability.profiles;
    std::sort(profiles.begin(), profiles.end(), [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
    const auto build = [&] { return take(skirmish::build_land_start(fixture, inputs, bindings)); };
    const auto built = build();
    const auto& rules = built.content.land.reinforcement;
    const auto* row = rules.prevention(tower);
    expect(row && row->radius == whole(100) && !row->needs_power && rules.preventions.size() == 2
        && rules.preventions[0].type < rules.preventions[1].type && rules.prevention(type_id(other.id))
        && !rules.prevention(type_id(site.id)) && !rules.prevention(type_id(factory.id)),
        "LC-45: only the completed type supplements the ordered static rules");
    expect(rules.allow_fraction == Fixed::from_raw(Fixed::scale / 4)
        && built.content.economy.population_allow_fraction == rules.allow_fraction,
        "LC-48/WR-04: the shown land population rounds with the call-in check's allowance");
    expect(built.content.economy.vulnerability == whole(-2) && built.content.economy.vulnerability_frames == 90,
        "LR5-22: a land battle uses the land vulnerability pair");
    inputs.pad_prevention_radii.at(tower) = whole(101);
    const auto changed = build();
    const auto mismatch = sim::describe_mismatch(built.start.identity, changed.start.identity);
    expect(mismatch && mismatch->message.ends_with("land-start-rules")
        && built.start.setup.content_identity == changed.start.setup.content_identity
        && built.start.identity.sha256 != changed.start.identity.sha256,
        "LC-45: changing the applied radius changes the rules and match digests");
    auto common = *inputs.common.tables;
    inputs.common.tables = &common;
    units::LandStaticObject existing;
    existing.id = "mod_TOWER"; existing.reinforcement_prevention_radius = whole(7);
    common.land_static_objects.push_back(existing);
    const auto preferred = build();
    const auto* prior = preferred.content.land.reinforcement.prevention(tower);
    expect(prior && prior->radius == whole(7) && preferred.content.land.reinforcement.preventions.size() == 2,
        "LC-45: an existing common rule wins once");
    existing.reinforcement_prevention_radius = Fixed{};
    inputs.static_tables.land_static_objects.push_back(existing);
    expect(!build().content.land.reinforcement.prevention(tower), "LC-45: an explicit static zero wins over both sources");
    inputs.static_tables.land_static_objects.pop_back();
    common.land_static_objects.pop_back();
    tables.units.front().production.buildable.clear();
    expect(!build().content.land.reinforcement.prevention(tower), "LC-45: a site without a pad offer contributes nothing");
    tables.units.front() = pad;
    tables.units[1].production.build_time_seconds.reset();
    expect(!build().content.land.reinforcement.prevention(tower), "LC-45: an unavailable site contributes nothing");
    tables.units[1] = site;
    std::erase_if(profiles, [&](const auto& health) { return health.type_id == tower; });
    expect(!build().content.land.reinforcement.prevention(tower), "LC-45: a missing final body contributes nothing");

    // Keep the bound offers and rules. Isolate prevention with clear terrain, no fog and ample room.
    TacticalSetup setup;
    setup.domain = BattleDomain::land; setup.seed = 17; setup.content_identity = built.start.setup.content_identity;
    setup.players = built.start.setup.players;
    setup.units = {{1, type_id(factory.id), 1, {whole(100), whole(100), {}}},
                   {2, type_id(pad.id), 2, {whole(300), whole(300), {}}}};
    TacticalContent content;
    content.domain = BattleDomain::land; content.land_terrain = built.content.land_terrain;
    content.land = built.content.land; content.durability = built.content.durability;
    content.land.point_objects = {type_id(factory.id), type_id(pad.id)};
    std::sort(content.land.point_objects.begin(), content.land.point_objects.end());
    content.land.reinforcement.base_capacity = 5;
    content.economy = built.content.economy;
    for (auto& player : content.economy.players) player.credits = whole(100);
    auto session = take(TacticalSession::create(setup, content));
    const sim::InlineExecutor executor;
    const auto unit = type_id(company.id);
    const sim::math::Vec3 inside{whole(340), whole(300), {}}, outside{whole(500), whole(300), {}};
    take(session.submit({{0, 1, 1}, {1}, BuyPayload{unit}}));
    take(session.submit({{0, 2, 1}, {2}, PadBuildPayload{type_id(site.id)}}));
    bool building = false;
    for (int tick = 0; tick < 120; ++tick) {
        take(session.step(executor));
        if (!building && session.pads().at(2).under_construction) {
            building = true;
            expect(take(session.reinforcement_point(1, unit, inside)), "LC-45: the site does not block the landing");
        }
        if (session.pads().at(2).constructed && !session.ledgers().front().pool.empty()) break;
    }
    const auto child = session.unit_state(session.pads().at(2).constructed);
    expect(building && child && child->type_id == tower && child->owner == 2
        && !take(session.reinforcement_point(1, unit, inside)) && take(session.reinforcement_point(2, unit, inside))
        && take(session.reinforcement_point(1, unit, outside)), "LC-45: the completed tower blocks only enemies inside");
    const auto& buyer = session.ledgers().front();
    expect(buyer.pool_tokens.size() == 1, "LC-45: the factory purchase reaches the pool");
    if (buyer.pool_tokens.size() != 1) return;
    const auto token = buyer.pool_tokens.front();
    take(session.submit({{session.completed_tick(), 1, 2}, {}, ReinforcePayload{unit, inside, token}}));
    const auto refused = take(session.step(executor));
    const auto events = refused.snapshot->events();
    expect(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == EventKind::order_rejected && event.sequence == 2 && event.reason == RejectReason::invalid_position;
    }) && session.ledgers().front().pool_tokens == std::vector<std::uint64_t>{token} && session.land_landings().empty(),
        "LC-45: the order independently refuses the landing without spending the token");
    take(session.submit({{session.completed_tick(), 1, 3}, {}, ReinforcePayload{unit, outside, token}}));
    take(session.step(executor));
    expect(session.ledgers().front().pool.empty() && session.land_landings().size() == 1,
        "LC-45: the same token admits a landing outside the radius");
}

void capture_bindings(const skirmish::Fixture& fixture, skirmish::LandStartInputs inputs) {
    const auto bindings = explicit_bindings(*inputs.common.tables);
    auto& pads = inputs.pad_tables;
    pads.domain = BattleDomain::land;
    units::UnitType seller; seller.id = "Survey_Post";
    seller.production.buildable = {{"Mod_Dawn", {"Quick"}}};
    units::UnitType card; card.id = "Quick";
    card.production.upgrade_object = true;
    card.production.production_queue = "Tactical_Upgrades";
    card.production.build_cost_multiplayer = whole(100);
    card.production.build_time_seconds = whole(1);
    card.production.current_allies = 1;
    card.inactive_abilities = {"Battlefield_Modifier_Ability Quick"};
    units::BattlefieldBonus effect;
    effect.all_allies = true; effect.category = 17; effect.capture_delta = Fixed::from_ratio(-1, 2).value();
    card.production.battlefield_bonuses.push_back(effect);
    pads.units = {card};
    inputs.static_tables.units = {seller};
    const auto place = [&](const std::string& id, std::uint32_t record) {
        skirmish::MapPlacement placement;
        placement.type = id; placement.record = record; placement.owner_index = 2;
        placement.position = {whole(record == 20 ? 200 : 600), whole(300), {}};
        placement.orientation_degrees.emplace();
        inputs.common.placements.push_back(placement);
        units::LandStaticObject point;
        point.id = id; point.reinforcement_point = true; point.capture_point = true;
        point.capture_radius = whole(100); point.capture_seconds = whole(2);
        point.affiliation = "Mod_Dawn, Mod_Dusk";
        inputs.static_tables.land_static_objects.push_back(point);
    };
    const auto check = [&](bool available) {
        const auto built = take(skirmish::build_land_start(fixture, inputs, bindings));
        const auto& rules = built.content.economy;
        const auto* menu = rules.menu(skirmish::type_id(seller.id), skirmish::faction_id("Mod_Dawn"));
        const auto* option = menu ? menu->find(skirmish::type_id(card.id)) : nullptr;
        expect(option && option->available == available && option->disabled_reason.empty() == available
            && rules.capture_upgrade(option->type), "a placed seller needs another admitted, matching timed point");
        if (!available && option) {
            PlayerEconomy ledger; ledger.player = 1; ledger.credits = whole(500);
            EconomyPlayer player; player.player = 1;
            expect(queue_build(ledger, player, rules, *option, 1, 0) == RejectReason::cannot_produce
                && ledger.credits == whole(500) && ledger.queues[1].empty(), "no target means no charge or queue entry");
        }
        return built.start.setup.content_identity;
    };
    place(seller.id, 20);
    auto& physical = inputs.static_tables.land_static_objects.front();
    physical.fog.reveal = true; physical.fog.range = whole(140);
    physical.living_projectile_collision = true; physical.influences_capture = false;
    check(false);
    place("Remote_Point", 21);
    auto& target = inputs.static_tables.land_static_objects.back();
    const auto before = check(true);
    {
        auto mixed = inputs;
        auto plate = card;
        plate.id = "Vehicle_Block";
        plate.production.battlefield_bonuses.clear();
        plate.production.ability_enables.push_back({"plate", {"Receiver"}, {}, true});
        plate.inactive_abilities = {"Enable_Ability Switch"};
        mixed.pad_tables.units.push_back(plate);
        mixed.pad_tables.rebuild_unit_name_index();
        mixed.static_tables.units.front().production.buildable.front().types.push_back(plate.id);
        const auto built = take(skirmish::build_land_start(fixture, mixed, bindings));
        const auto& rules = built.content.economy;
        const auto* menu = rules.menu(skirmish::type_id(seller.id), skirmish::faction_id("Mod_Dawn"));
        const auto* capture = menu ? menu->find(skirmish::type_id(card.id)) : nullptr;
        const auto* block = menu ? menu->find(skirmish::type_id(plate.id)) : nullptr;
        expect(menu && menu->options.size() == 2 && capture && capture->available,
            "a placed capture menu keeps its useful claim beside a block card");
        expect(block && !block->available && !block->disabled_reason.empty(),
            "LC-108: a placed menu shows a block card with no eligible target, but does not sell it");
    }
    {
        auto plain = inputs;
        plain.static_tables.units.clear();
        plain.pad_tables.units.clear();
        const auto reference = take(skirmish::build_land_start(fixture, plain, bindings));
        const auto offered = take(skirmish::build_land_start(fixture, inputs, bindings));
        const auto& base = reference.content;
        const auto& content = offered.content;
        const auto id = skirmish::type_id(seller.id);
        const auto* influence = content.economy.pads.candidate(id);
        const auto* original = base.economy.pads.candidate(id);
        expect(reference.start.setup.units == offered.start.setup.units
            && content.land.point_objects == base.land.point_objects && content.land.occupations == base.land.occupations
            && content.combat == base.combat && content.durability == base.durability
            && !content.sensors.empty() && content.sensors == base.sensors
            && content.economy.pads.capture == base.economy.pads.capture
            && original && influence && *influence == *original && influence->collidable && !influence->influences,
            "adding a research menu preserves placed roots, physical profiles and the producer's static capture flags");
    }
    pads.units.back().production.battlefield_bonuses.front().category++;
    expect(check(true) != before, "the capture stacking category participates in land agreement");
    target.reinforcement_point = false;
    check(false); // census-only
    target.reinforcement_point = true;
    target.capture_seconds = Fixed{};
    check(false);
    target.capture_seconds = Fixed::from_ratio(1, 10).value();
    check(false); // already completes in one service
    target.capture_seconds = whole(2);
    target.capture_radius = Fixed{};
    check(false);
    target.capture_radius = whole(100);
    target.affiliation = "Mod_Dusk";
    check(false);
}

// WLEN-42: an unscripted placed obstacle with health of its own, that projectiles can hit and that is a valid target, gets the
// land body rows that make it damageable. Without any one of those inputs it stays indestructible scenery (WLEN-41).
void destructible_obstacle_contract() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-land-destructible-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { testing::remove_temp_directory(path); } } cleanup{root};
    const auto load = [&](std::string_view label, std::string_view tags, std::string_view objects = {}) {
        const auto directory = root / label;
        setup_map_golden::write_team_corpus(directory, 4, 0.0F, 0.0F, true);
        {
            std::fstream ted(directory / "art/maps/team_contract.ted", std::ios::binary | std::ios::in | std::ios::out);
            ted.seekp(8 + 6 + 2); // root chunk header, version mini, kind mini header
            ted.put(static_cast<char>(assets::MapKind::land));
        }
        std::ofstream(directory / "xml/markers.xml") << "<Objects>"
            "<Props_Generic Name=\"SYNTH_OIVRHNPFF4K4\"><Behavior>SELECTABLE, IDLE, LAND_OBSTACLE</Behavior>"
            "<Affiliation>Hostile</Affiliation><CategoryMask>Structure</CategoryMask>" << tags << "</Props_Generic>" << objects
            << "</Objects>";
        const std::array layers{vfs::MountSpec{"destructible", directory, "data", {}}};
        const auto fs = take(vfs::Vfs::mount(layers));
        const auto catalog = take(data::load_catalog(fs, data::Profile::foc));
        skirmish::Fixture map;
        map.map = "data/art/maps/team_contract.ted";
        units::UnitTables empty;
        auto read = take(skirmish::read_land_start_inputs(map, fs, catalog.catalog, empty));
        const auto& rows = read.static_tables.land_static_objects;
        testing::require(rows.size() == 1 && rows.front().land_obstacle, "WLEN-42 the placed prop is a static obstacle");
        return read;
    };
    const auto body = [](const skirmish::LandStartInputs& read) {
        const auto* row = read.pad_tables.find("SYNTH_OIVRHNPFF4K4");
        return row != nullptr && row->hull && row->hull->raw() > 0;
    };
    const auto admitted = [&](std::string_view label, std::string_view tags) { return body(load(label, tags)); };
    const std::string shootable = "<Collidable_By_Projectile_Living>Yes</Collidable_By_Projectile_Living>";
    expect(admitted("plain", "<Tactical_Health>50</Tactical_Health>" + shootable),
        "WLEN-42 an unscripted obstacle with health that projectiles hit gets a damageable land body");
    expect(!admitted("no-health", shootable), "WLEN-41 an obstacle without health stays indestructible");
    expect(!admitted("zero-health", "<Tactical_Health>0</Tactical_Health>" + shootable),
        "WLEN-41 an obstacle with zero health stays indestructible");
    expect(!admitted("unshootable", "<Tactical_Health>50</Tactical_Health>"),
        "WLEN-41 an obstacle projectiles do not hit stays indestructible");
    expect(!admitted("immune", "<Tactical_Health>50</Tactical_Health><Immune_To_Damage>Yes</Immune_To_Damage>" + shootable),
        "WLEN-41 an obstacle immune to damage stays indestructible");
    expect(!admitted("not-target", "<Tactical_Health>50</Tactical_Health><Is_Valid_Target>No</Is_Valid_Target>" + shootable),
        "WLEN-41 an obstacle that is not a valid target stays indestructible");

    // WLEN-42, LC-108: a destructible capture point keeps its body and still sells its supported capture card, once.
    const auto point = load("capture-point", "<LandBehavior>CAPTURE_POINT</LandBehavior><Tactical_Health>500</Tactical_Health>"
        "<Capture_Point_Radius>100</Capture_Point_Radius><Capture_Point_Transition_Time_Seconds>5</Capture_Point_Transition_Time_Seconds>"
        "<Tactical_Buildable_Objects_Multiplayer>Rebel, Fixture_Secure, Fixture_Sealed</Tactical_Buildable_Objects_Multiplayer>" + shootable,
        "<UpgradeObject Name=\"Fixture_Secure\"><Affiliation>Rebel</Affiliation>"
        "<Tactical_Build_Cost_Multiplayer>400</Tactical_Build_Cost_Multiplayer><Tactical_Build_Time_Seconds>6</Tactical_Build_Time_Seconds>"
        "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue>"
        "<Build_Limit_Current_For_All_Allies>1</Build_Limit_Current_For_All_Allies>"
        "<Abilities SubObjectList=\"Yes\"><Battlefield_Modifier_Ability Name=\"Quick\">"
        "<Activation_Style>Ground_Automatic</Activation_Style><Apply_To_All_Allies>Yes</Apply_To_All_Allies>"
        "<Stacking_Category>17</Stacking_Category><Capture_Point_Time_Multiplier>0.5</Capture_Point_Time_Multiplier>"
        "</Battlefield_Modifier_Ability></Abilities></UpgradeObject>"
        "<UpgradeObject Name=\"Fixture_Sealed\"><Affiliation>Rebel</Affiliation>"
        "<Tactical_Build_Cost_Multiplayer>300</Tactical_Build_Cost_Multiplayer>"
        "<Tactical_Production_Queue>Tactical_Upgrades</Tactical_Production_Queue></UpgradeObject>");
    const auto* pad = point.pad_tables.find("SYNTH_OIVRHNPFF4K4");
    const auto* menu = point.static_tables.find("SYNTH_OIVRHNPFF4K4");
    expect(body(point) && pad->production.buildable.empty(),
        "WLEN-42 a destructible capture point keeps its damageable body and no second, unfiltered menu");
    expect(menu && menu->production.buildable.size() == 1 && menu->production.buildable.front().faction == "Rebel"
            && menu->production.buildable.front().types == std::vector<std::string>{"Fixture_Secure"}
            && point.pad_tables.find("Fixture_Secure"),
        "LC-108 a destructible capture point sells only its supported capture card");
    skirmish::SkirmishStart start;
    start.setup.domain = BattleDomain::land;
    skirmish::StartInputs source;
    source.tables = &point.pad_tables;
    const auto rules = skirmish::economy_rules(start, source, point.pad_tables, false, nullptr, point.static_tables.units);
    const auto station = skirmish::type_id("SYNTH_OIVRHNPFF4K4");
    const auto* offers = rules ? rules.value().menu(station, skirmish::faction_id("Rebel")) : nullptr;
    expect(offers && offers->station_producer && offers->options.size() == 1
            && offers->options.front().type == skirmish::type_id("Fixture_Secure") && offers->options.front().available
            && std::count_if(rules.value().menus.begin(), rules.value().menus.end(),
                [&](const auto& row) { return row.station == station; }) == 1,
        "WLEN-42 the destructible capture point has exactly one menu, with its Secure Area card");
}

void contracts() {
    destructible_obstacle_contract();
    {
        eawr::presentation::godot_backend::live_session::FixtureFleetOrigins origins;
        auto slots = skirmish::m2_fixture().slots;
        origins.inherit(slots[0].slot); origins.inherit(slots[1].slot);
        slots[1].fleet = {"authored-land-company"}; origins.authored(slots[1].slot);
        auto land = slots;
        origins.clear_implicit(land);
        expect(land[0].fleet.empty() && land[1].fleet == slots[1].fleet,
            "land discards fixture fleets while preserving explicitly supplied forces");
        expect(!slots[0].fleet.empty(), "space fixture fleet stays unchanged");
        origins.reset(); origins.inherit(slots[1].slot);
        land = slots; origins.clear_implicit(land);
        expect(!land[0].fleet.empty() && land[1].fleet.empty(), "a replaced roster resets implicit origins");
    }
    setup_domain_contract();
    units::UnitTables tables; tables.domain = BattleDomain::land;
    units::LandCompany company;
    company.team_type_authored = true; company.team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
    company.id = "Mod_Aurora_Company"; company.team_max_speed = whole(40); company.max_squad_size = 2;
    units::LandCompanyMember member;
    member.type = "Mod_Aurora_Member"; member.kind = units::LandObjectKind::infantry;
    member.create_team = true; member.movement_class = "mod-movement"; member.max_speed = whole(40);
    member.locomotor = "MOD_LOCOMOTOR";
    units::LandLocomotionData authored;
    authored.rate_of_turn = whole(24); authored.scale_factor = whole(1); authored.soft_radius = whole(1);
    authored.hard_x = authored.hard_y = whole(1);
    authored.formation_spacing = Fixed::from_ratio(1, 5).value(); authored.collision_class = units::LandCollisionGroup::infantry;
    company.locomotion = {authored, authored}; company.formation_spacing = authored.formation_spacing;
    company.members = {member, member}; tables.land_companies.push_back(company);
    tables.land_movement_classes = {{"mod-movement", {"Clear"}}};
    tables.constants.scalars.push_back({"Object_Max_Speed_Multiplier_Land", Fixed::from_ratio(1, 32).value(), {}});
    skirmish::Fixture fixture;
    fixture.map = "data/custommaps/aurora.ted"; fixture.map_sha256 = std::string(64, 'a'); fixture.seed = 17;
    fixture.slots = {{1, "Mod_Dawn", 0, true, {}}, {2, "Mod_Dusk", 1, true, {}}};
    skirmish::LandStartInputs inputs;
    inputs.map.kind = assets::MapKind::land;
    inputs.map.lobby.capacity = 8; inputs.map.lobby.new_markers = true;
    inputs.map.lobby.start_positions = std::vector<assets::Vec2f>{{0, 0}, {1, 1}};
    inputs.map.terrain.emplace(); auto& terrain = *inputs.map.terrain;
    terrain.width = terrain.height = 48; terrain.materials.emplace_back();
    terrain.samples.resize(48 * 48);
    for (int i = 0; i < 48 * 48; ++i) for (unsigned b = 0; b < 4; ++b)
        inputs.map.raw_passability.push_back(static_cast<std::byte>(b == 0 ? 1 : 0));
    inputs.common.match_defaults.max_tech = 5;
    // The stock gameconstants.xml values; a start never defaults them (land_fog_rules refuses zero).
    inputs.common.land_fog_cell_size = whole(15); inputs.common.land_fog_regrow_seconds = whole(6);
    inputs.common.map = fixture.map; inputs.common.map_sha256 = fixture.map_sha256; inputs.common.tables = &tables;
    inputs.common.factions = {{"Mod_Dawn", true, true, false}, {"Mod_Dusk", true, true, false}, {"Mod_Neutral", false, true, true}, {"Mod_Absent", false, false, false}};
    for (std::uint32_t i = 0; i < 8; ++i) inputs.common.lobby_colours.push_back({"mod-colour", {static_cast<std::uint8_t>(i), 0, 0}});
    for (std::uint32_t team = 0; team < 2; ++team) for (std::uint32_t spawn = 0; spawn < 4; ++spawn) {
        skirmish::MapPlacement p;
        p.record = team * 4 + spawn; p.type = team == 0 ? "Team_00_Spawn_Point_Marker" : "Team_01_Spawn_Point_Marker";
        p.marker = true; p.position = {whole(150 + team * 400), whole(150 + spawn * 140), {}}; p.orientation_degrees = {};
        p.orientation_degrees.emplace(); inputs.common.placements.push_back(p);
    }
    for (std::uint32_t owner = 0; owner < 5; ++owner) {
        skirmish::MapPlacement p;
        p.record = 10 + owner; p.type = "mod-prop"; p.owner_index = static_cast<std::int32_t>(owner);
        p.position = {whole(100), whole(100), {}}; p.orientation_degrees.emplace();
        p.decoration = true; p.discardable = false; inputs.common.placements.push_back(p);
    }
    for (const auto& faction : {"Mod_Dawn", "Mod_Dusk"}) {
        skirmish::LandFactionStart row; row.faction = faction; row.forces = {company.id};
        row.company_cap = take(sim::galactic::parse_income_curve("0,12, 1,12, 8,5")); inputs.factions.push_back(row);
    }
    research_bindings(fixture, inputs, tables);
    capture_bindings(fixture, inputs);
    auto bindings = explicit_bindings(tables);
    pad_prevention(fixture, inputs, bindings);
    builder_products(fixture, inputs, bindings);
    const auto authored_inputs = adapter_inputs(tables);
    {
        auto legacy = inputs;
        legacy.map.lobby.new_markers = false;
        legacy.map.lobby.start_positions.reset();
        legacy.common.new_markers = false;
        legacy.common.placements[3].orientation_degrees->z = whole(-52);
        legacy.common.placements[7].orientation_degrees->z = whole(117);
        const auto opposed = take(skirmish::build_land_start(fixture, legacy, bindings));
        expect(opposed.content.economy.player(1)->reinforcement_yaw == whole(-52)
            && opposed.content.economy.player(2)->reinforcement_yaw == whole(117),
            "LR5-02: reinforcement facing follows each assigned spawn in reverse marker order");
        auto game = take(TacticalSession::create(opposed.start.setup, opposed.content));
        expect(game.submit({{0, 1, 0}, {}, QuitPayload{}}).has_value(), "two-team legacy land start admits Quit");

        auto allied = fixture;
        allied.slots[1].team = allied.slots[0].team;
        const auto refused = skirmish::build_land_start(allied, legacy, bindings);
        expect(!refused && refused.error().message == "Choose at least two different teams.",
            "two factions and enough spawn markers cannot replace an opposing land team");
        allied.slots.push_back({3, "Mod_Dawn", 1, true, {}});
        expect(skirmish::build_land_start(allied, legacy, bindings).has_value(),
            "legacy land teammates may keep different factions when a later row supplies the opponent");
    }
    {   // PL-02, PL-05: the console's box is the model's, whatever the authored hard extents say; it blocks at its scale.
        auto boxed = tables;
        for (auto& row : boxed.land_companies) for (auto& body : row.locomotion) {
            body.scale_factor = Fixed::from_ratio(7, 4).value();
            body.hard_x = body.hard_y = whole(28);
            body.collision_x = whole(20); body.collision_y = whole(32);
            body.collision_centre_y = whole(-8);
        }
        const std::array<std::string, 1> selected{company.id};
        const auto bound = take(skirmish::build_land_bindings(boxed, selected, authored_inputs));
        const auto& body = bound.land.companies.front().members.front();
        expect(body.model_half == sim::math::Vec2{whole(20), whole(32)} && body.world_half == sim::math::Vec2{whole(35), whole(56)},
            "a member carries its model box unscaled and scaled");
        expect(body.model_centre == sim::math::Vec2{{}, whole(-8)} && body.world_centre == sim::math::Vec2{{}, whole(-14)},
            "with its centre where the model has it");
        expect(body.hard_x == whole(49) && body.hard_y == whole(49), "its hard extents stay the authored ones times the scale");
    }
    scripted_placements(fixture, inputs, authored_inputs);
    domination_start(fixture, inputs);
    // Menu start (no bindings file) uses this default: Clear is bit 1, the build is deterministic, all 8 seats have capacity.
    expect(!authored_inputs.unverified_passability_bits.empty() && authored_inputs.unverified_passability_bits.front().name == "Clear"
        && authored_inputs.unverified_passability_bits.front().bits == 1, "default land content gates start with the Clear bit");
    expect(authored_inputs.last_known_capacity.size() == 8 && authored_inputs.last_known_capacity.at(8) == 50, "default land content covers eight seats");
    expect(adapter_inputs(tables).unverified_passability_bits.size() == authored_inputs.unverified_passability_bits.size(), "default land content is deterministic");
    // #9426 (HCB-12f): a land start carries the faction beacon rule of every commandable lobby player whose faction declares one,
    // keyed by the player's id and ascending; a faction without a rule gets none (the session then rejects its beacon).
    {
        auto beacon_inputs = inputs;
        beacon_inputs.common.factions[0].beacon = TacticalSetup::BeaconRule{0, 777, 300};
        const auto with_beacon = take(skirmish::build_land_start(fixture, beacon_inputs, authored_inputs));
        const auto dawn = std::find_if(with_beacon.start.players.begin(), with_beacon.start.players.end(),
            [](const auto& row) { return row.lobby && row.faction == "Mod_Dawn"; });
        expect(dawn != with_beacon.start.players.end() && with_beacon.start.setup.beacon_rules.size() == 1
                && with_beacon.start.setup.beacon_rules.front().player == dawn->player.player_id
                && with_beacon.start.setup.beacon_rules.front().type == 777 && with_beacon.start.setup.beacon_rules.front().lifetime_frames == 300,
            "#9426: a land start carries the beacon rule of a faction that declares one, and none for a faction that does not");
        auto land_session = take(TacticalSession::create(with_beacon.start.setup, with_beacon.content));
        const auto owner = with_beacon.start.setup.beacon_rules.front().player;
        expect(land_session.submit({{0, owner, 1}, {}, BeaconPayload{{whole(100), whole(100), {}}}}).has_value(),
            "#9426: the land session of a land start admits the beacon of a declared faction");
    }
    const auto authored_start = take(skirmish::build_land_start(fixture, inputs, authored_inputs));
    income_research(fixture, inputs, authored_inputs);
    losing_team_bonus(fixture, inputs, authored_inputs);
    weatherproof_card(fixture, inputs, authored_inputs);
    {
        auto mod_tables = tables;
        auto& admitted = mod_tables.land_movement_classes.front().passabilities;
        admitted = {"cLeAr", "wAtEr", "None"};
        auto mod_inputs = inputs;
        mod_inputs.common.tables = &mod_tables;
        const auto built = take(skirmish::build_land_start(fixture, mod_inputs, adapter_inputs(mod_tables)));
        const auto masks = built.content.land_terrain->movement_masks();
        expect(masks.size() == 1 && masks.front().bits == 33, "mod movement class admits clear and water at their TED bits");
        admitted.push_back("UnknownSurface");
        const auto refused = skirmish::build_land_start(fixture, mod_inputs, adapter_inputs(mod_tables));
        expect(!refused && refused.error().message.find("UnknownSurface") != std::string::npos,
            "an unknown terrain name refuses the entire mod movement-class mask");
    }
    {
        auto different_ground = inputs;
        different_ground.map.terrain->samples.front().height_sample = 1;
        const auto other = take(skirmish::build_land_start(fixture, different_ground, authored_inputs));
        const auto ground_mismatch = sim::describe_mismatch(authored_start.start.identity, other.start.identity);
        expect(ground_mismatch && ground_mismatch->message.ends_with("land-content"),
            "a decoded height difference must break agreement even with the same map name and advertised digest");
    }
    {
        auto duplicate_inputs = inputs;
        duplicate_inputs.factions[0].company_cap = take(sim::galactic::parse_income_curve("1,10, 1,10, 5,10", true));
        duplicate_inputs.factions[0].company_cap_duplicate_x = true;
        const auto duplicate_start = take(skirmish::build_land_start(fixture, duplicate_inputs, authored_inputs));
        expect(duplicate_start.content.land.reinforcement.caps[0].value == 10,
            "duplicate land cap points allow the authored curve to start");
        expect(std::count_if(duplicate_start.notes.begin(), duplicate_start.notes.end(), [](const auto& note) {
            return note.find("duplicate x accepted") != std::string::npos;
        }) == 1, "one duplicate curve note per faction");
    }
    {
        auto capture_tables = tables;
        units::UnitType active; active.id = "Influencing"; active.influences_capture = true; active.living_projectile_collision = true; // WBP-50: only collidable objects are in the capture query
        units::UnitType inactive; inactive.id = "NonInfluencing"; inactive.influences_capture = false; inactive.living_projectile_collision = true;
        capture_tables.units = {active, inactive};
        auto capture_inputs = inputs; capture_inputs.common.tables = &capture_tables;
        const auto built = take(skirmish::build_land_start(fixture, capture_inputs, explicit_bindings(capture_tables)));
        const std::array<Player, 3> players{{{1, 1, 1, 0}, {2, 2, 2, 0}, {3, 3, 3, 0}}};
        const CaptureProfile point{900, whole(100), Fixed{}, {1, 2}};
        const std::array<CaptureCandidate, 2> candidates{{
            {{1, 1, {}}, skirmish::type_id(active.id)}, {{2, 2, {}}, skirmish::type_id(inactive.id)}}};
        PadState state{};
        expect(service_capture(point, state, 3, 3, players, candidates, built.content.economy.pads, 99, {}) == 1,
            "LC-53: a non-influencing enemy on the point does not contest the influencing unit");
        state = {};
        expect(service_capture(point, state, 3, 3, players, std::span{candidates}.last(1), built.content.economy.pads, 99, {}) == 3,
            "LC-53: a non-influencing unit alone cannot capture");
        // WBP-50 (K1203): a body outside the projectile-collidable query (a map prop, or any type without the flag) never contests a
        // point and never captures it; a prop type with no row gets an explicit non-candidate entry from the start.
        {
            auto prop_tables = capture_tables;
            units::UnitType soft_body; soft_body.id = "NotCollidable"; soft_body.influences_capture = true; // flag absent: default false
            prop_tables.units.push_back(soft_body);
            auto prop_inputs = capture_inputs; prop_inputs.common.tables = &prop_tables;
            const auto with_prop = take(skirmish::build_land_start(fixture, prop_inputs, explicit_bindings(prop_tables)));
            const std::array<CaptureCandidate, 2> mixed{{
                {{1, 1, {}}, skirmish::type_id(active.id)}, {{2, 2, {}}, skirmish::type_id(soft_body.id)}}};
            state = {};
            expect(service_capture(point, state, 3, 3, players, mixed, with_prop.content.economy.pads, 99, {}) == 1,
                "WBP-50: a body outside the projectile-collidable query does not contest the capturing unit");
            state = {};
            expect(service_capture(point, state, 3, 3, players, std::span{mixed}.last(1), with_prop.content.economy.pads, 99, {}) == 3,
                "WBP-50: a body outside the projectile-collidable query cannot capture");
        }
    }
    // LC-85/86: the start carries the land fog grid over the whole 48 x 48 sample terrain (960 units, 64 cells of 15,
    // row 0 at the top) and the sensor rows of the land types that reveal; the constants come from the start inputs.
    {
        const auto& grid = authored_start.content.fog;
        expect(grid && grid->cells_wide == 64 && grid->cells_tall == 64 && grid->cell_size == whole(15)
                && grid->map_left == Fixed{} && grid->map_top == whole(960) && grid->ramp_down_step == 21,
            "the land start binds a fog grid over the whole terrain from DesiredLandFOWCellSize and LandFOWRegrowTime");
        expect(authored_start.content.sensors.empty(), "land types without a reveal behaviour produce no sensor rows");
        auto coarse = inputs;
        coarse.common.land_fog_cell_size = whole(30); coarse.common.land_fog_regrow_seconds = whole(12);
        const auto coarse_start = take(skirmish::build_land_start(fixture, coarse, authored_inputs));
        const auto& coarse_grid = coarse_start.content.fog;
        expect(coarse_grid && coarse_grid->cells_wide == 32 && coarse_grid->cell_size == whole(30) && coarse_grid->ramp_down_step == 10,
            "the authored land fog constants decide the grid and the ramp");
        expect(coarse_start.start.identity.sha256 != authored_start.start.identity.sha256,
            "the fog constants are part of the land match identity");
        auto unread = inputs;
        unread.common.land_fog_cell_size = Fixed{};
        expect(!skirmish::build_land_start(fixture, unread, authored_inputs), "a land start without the fog constants is refused, not defaulted");
        auto lopsided = inputs;
        lopsided.map.terrain->height = 25; lopsided.map.terrain->samples.resize(48 * 25);
        lopsided.map.raw_passability.resize(48 * 25 * 4);
        const auto refused = skirmish::build_land_start(fixture, lopsided, authored_inputs);
        expect(!refused && refused.error().message.find("square") != std::string::npos,
            "a terrain whose axes get different cell sizes is refused with a named reason");
        auto sensor_tables = tables;
        units::UnitType revealer;
        revealer.id = "Mod_Aurora_Member"; revealer.kind = units::UnitKind::ship;
        revealer.reveal = true; revealer.fow_reveal_range = whole(130); revealer.multisample_fow = true;
        sensor_tables.units.push_back(revealer);
        auto sensor_inputs = inputs; sensor_inputs.common.tables = &sensor_tables;
        const auto sensed = take(skirmish::build_land_start(fixture, sensor_inputs, explicit_bindings(sensor_tables)));
        expect(sensed.content.sensors.size() == 1 && sensed.content.sensors[0].type_id == skirmish::type_id("Mod_Aurora_Member")
                && sensed.content.sensors[0].reveals && sensed.content.sensors[0].reveal_range == whole(130)
                && sensed.content.sensors[0].multisample && sensed.content.sensors[0].dense_multiplier == Fixed::from_raw(Fixed::scale / 2),
            "a land type's reveal inputs become its sensor row");
    }
    auto static_inputs = inputs;
    units::LandStaticObject prop;
    prop.id = "mod-prop"; prop.xml_type = "Props_Generic"; prop.land_obstacle = true;
    prop.width = whole(60); prop.height = whole(100); prop.x_offset = whole(-30); prop.y_offset = whole(-50);
    prop.fine_tune = false; prop.scale_factor = whole(1);
    static_inputs.static_tables.land_static_objects.push_back(prop);
    auto static_gates = authored_inputs;
    static_gates.unverified_passability_bits = {{"Clear", 1}, {"ModObstacle", 2}};
    skirmish::LandStaticGate prop_gate; prop_gate.type = prop.id; prop_gate.primary_passability = 2;
    static_gates.unverified_static_objects.push_back(prop_gate);
    const auto static_start = take(skirmish::build_land_start(fixture, static_inputs, static_gates));
    {
        const auto id = skirmish::type_id(prop.id);
        // WLEN-53 removes the two playable placements. All three remaining props must reach the session.
        const auto placed_props = [id](const skirmish::LandStart& built) {
            return std::count_if(built.start.setup.units.begin(), built.start.setup.units.end(),
                [id](const auto& unit) { return unit.type_id == id; });
        };
        const auto* excluded = static_start.content.economy.pads.candidate(id);
        expect(placed_props(static_start) == 3 && excluded && excluded->type == id && excluded->influences && !excluded->collidable,
            "WBP-50: a placed obstacle without projectile collision cannot contest even with influence enabled");
        auto collidable_inputs = static_inputs;
        collidable_inputs.static_tables.land_static_objects.front().living_projectile_collision = true;
        const auto collidable_start = take(skirmish::build_land_start(fixture, collidable_inputs, static_gates));
        const auto* included = collidable_start.content.economy.pads.candidate(id);
        expect(placed_props(collidable_start) == 3 && included && included->type == id && included->influences && included->collidable,
            "WBP-50: an authored collidable structure can contest");

        // The geometry stays fixed. The applied capture rule belongs to the match agreement.
        const auto& before = static_start.start.identity;
        const auto& after = collidable_start.start.identity;
        const auto rules = [](const sim::MatchIdentity& identity) {
            return std::find_if(identity.domains.begin(), identity.domains.end(),
                [](const auto& domain) { return domain.name == "land-start-rules"; });
        };
        const auto old_rules = rules(before);
        const auto new_rules = rules(after);
        expect(old_rules != before.domains.end() && new_rules != after.domains.end()
                && old_rules->digest != new_rules->digest && before.sha256 != after.sha256,
            "WBP-50: changing only capture eligibility changes land-start-rules and the match digest");
        const auto mismatch = sim::describe_mismatch(sim::MatchAgreement{"same-build", before}, sim::MatchAgreement{"same-build", after});
        expect(static_start.start.setup.match_identity == before && collidable_start.start.setup.match_identity == after
                && mismatch && mismatch->code == sim::match_identity_mismatch_code
                && mismatch->message.find("land-start-rules") != std::string::npos,
            "WBP-50: peers disagree on the applied capture rule");

        auto prop_bindings = explicit_bindings(tables);
        skirmish::LandStaticBinding geometry;
        geometry.type = id; geometry.width = *prop.width; geometry.height = *prop.height;
        geometry.x_offset = *prop.x_offset; geometry.y_offset = *prop.y_offset;
        geometry.primary_passability = 2; geometry.fine_tune = false;
        prop_bindings.static_objects.push_back(geometry);
        const auto unbound = skirmish::build_land_start(fixture, inputs, prop_bindings);
        expect(!unbound && unbound.error().message == "land setup unit has no company or static-object content binding",
            "WBP-50: obstacle geometry alone cannot register a static type with the session");
        // Supply the session type as well as the footprint, with no decoded capture row.
        prop_bindings.land.static_objects.push_back(id);
        const auto unmapped = take(skirmish::build_land_start(fixture, inputs, prop_bindings));
        const auto* fallback = unmapped.content.economy.pads.candidate(id);
        expect(placed_props(unmapped) == 3 && fallback && fallback->type == id && !fallback->influences && !fallback->collidable,
            "WBP-50: a bound map prop without a decoded row cannot contest");
    }
    auto victory_inputs = static_inputs;
    victory_inputs.common.land_victory_condition = VictoryCondition::enemy_base_components_destroyed;
    auto& victory_prop = victory_inputs.static_tables.land_static_objects.front();
    victory_prop.behaviors = {"DUMMY_LAND_BASE_LEVEL_COMPONENT"};
    victory_prop.land_victory_relevant = true;
    const auto failures_before_objectives = checks.failures;
    const auto component_start = take(skirmish::build_land_start(fixture, victory_inputs, static_gates));
    expect(component_start.content.victory.starbase_types == std::vector<sim::tactical::TypeId>{skirmish::type_id(prop.id)},
        "LC-70 accepts the component behavior with land relevance");
    victory_prop.land_victory_relevant = false; victory_prop.victory_relevant = true;
    expect(!take(skirmish::build_land_start(fixture, victory_inputs, static_gates)).content.victory.starbase_types.empty(),
        "LC-70 accepts general relevance independently");
    victory_prop.victory_relevant = false;
    const auto irrelevant = take(skirmish::build_land_start(fixture, victory_inputs, static_gates));
    for (const auto* peer : {&component_start, &irrelevant}) {
        expect(peer->start.victory_condition == VictoryCondition::enemy_base_components_destroyed
            && peer->content.victory.condition == VictoryCondition::enemy_base_components_destroyed,
            "LC-70 both peers install the selected base component condition");
    }
    expect(irrelevant.content.victory.starbase_types.empty(),
        "LC-70 excludes an irrelevant tower despite its behavior");
    // The relevance flag also enters land-content through the canonical static table.
    // describe_mismatch names only the first difference, so check the resolved rules directly.
    const auto& relevant_id = component_start.start.identity;
    const auto& irrelevant_id = irrelevant.start.identity;
    const auto is_victory = [](const auto& domain) { return domain.name == "land-victory"; };
    const auto relevant_domain = std::find_if(relevant_id.domains.begin(), relevant_id.domains.end(), is_victory);
    const auto irrelevant_domain = std::find_if(irrelevant_id.domains.begin(), irrelevant_id.domains.end(), is_victory);
    expect(relevant_domain != relevant_id.domains.end(), "relevant component start includes land-victory");
    expect(irrelevant_domain != irrelevant_id.domains.end(), "irrelevant component start includes land-victory");
    if (relevant_domain != relevant_id.domains.end() && irrelevant_domain != irrelevant_id.domains.end())
        expect(relevant_domain->digest != irrelevant_domain->digest, "different objective types change the land-victory digest");
    const auto objective_mismatch = sim::describe_mismatch(relevant_id, irrelevant_id);
    expect(relevant_id.sha256 != irrelevant_id.sha256, "different objective types change the combined match digest");
    expect(objective_mismatch && objective_mismatch->code == sim::match_identity_mismatch_code,
        "peers disagree when the selected condition has different objective types");
    if (checks.failures != failures_before_objectives) {
        std::cerr << "LC-70 objective counts (land-relevant, irrelevant) "
            << component_start.content.victory.starbase_types.size() << ", " << irrelevant.content.victory.starbase_types.size()
            << " | peer comparison " << (objective_mismatch ? objective_mismatch->message : "no mismatch") << '\n';
    }
    victory_prop.victory_relevant = true; victory_prop.behaviors.clear();
    expect(take(skirmish::build_land_start(fixture, victory_inputs, static_gates)).content.victory.starbase_types.empty(),
        "LC-70 excludes a relevant wall without component behavior");
    expect(!static_start.content.land.occupations.empty() && static_start.start.setup.units.size() > authored_start.start.setup.units.size(),
        "custom blocking prop types enter the authored simulation without a name list");
    const auto prop_session = take(TacticalSession::create(static_start.start.setup, static_start.content));
    expect(!prop_session.land_occupancy()->admits(5, 5, 1), "authored rectangular prop footprint blocks cells at session creation");
    auto missing_extent = static_inputs;
    missing_extent.static_tables.land_static_objects.front().width.reset();
    const auto bad_prop = skirmish::build_land_start(fixture, missing_extent, static_gates);
    expect(static_cast<bool>(bad_prop), "WLPA-62/65: missing model and width produce an empty raster without refusal");
    const auto cells_for = [&](units::LandStaticObject value) {
        auto variant = static_inputs; variant.static_tables.land_static_objects.front() = std::move(value);
        const auto built = take(skirmish::build_land_start(fixture, variant, static_gates));
        expect(!built.content.land.occupations.empty(), "ordinary static object retains an occupation even with no raster samples");
        return built.content.land.occupations.front().primary_cells;
    };
    auto endpoint_prop = prop;
    // Nearest-cell rounding maps 99/109 together, while the far sample 119
    // reaches the next cell. Keep the extra endpoint sample observable after dedup.
    endpoint_prop.x_offset = whole(-1); endpoint_prop.y_offset = whole(-1);
    endpoint_prop.width = whole(20); endpoint_prop.height = whole(20);
    const auto exact_cells = cells_for(endpoint_prop);
    // LSL-08: a negative authored width (retail parses any float) is kept; it rasterizes no cells and never fails the start.
    auto negative_prop = endpoint_prop; negative_prop.width = whole(-1);
    expect(cells_for(negative_prop).empty(), "LSL-08: a negative obstacle width starts with an empty raster");
    endpoint_prop.width = whole(21);
    const auto nonexact_cells = cells_for(endpoint_prop);
    expect(exact_cells.size() == 1 && nonexact_cells.size() == 2,
        "WLPA-65: exact far endpoint excluded, nonexact next sample included");
    endpoint_prop.width = Fixed{};
    expect(cells_for(endpoint_prop).empty(), "WLPA-65: zero width has no samples");
    endpoint_prop.width = whole(40); endpoint_prop.height = whole(40);
    endpoint_prop.model_present = true; endpoint_prop.fine_tune.reset();
    endpoint_prop.collision_meshes.push_back(collision_fixture({
        {sim::math::Vec3{whole(-2), whole(-2), {}}, {whole(19), whole(-2), {}}, {whole(-2), whole(19), {}}}}));
    const auto refined_cells = cells_for(endpoint_prop);
    endpoint_prop.fine_tune = false;
    expect(!refined_cells.empty() && refined_cells.size() < cells_for(endpoint_prop).size(),
        "WLPA-64: default refinement tests collision triangles, leaving the model's empty region unoccupied");
    endpoint_prop.fine_tune.reset(); endpoint_prop.model_present = false;
    expect(cells_for(endpoint_prop).empty(), "WLPA-64: refined ordinary object without model contributes no occupation samples");
    {
        const auto field = [](std::uint32_t id, std::uint32_t value) {
            assets::RawField row; row.id = id;
            for (unsigned byte = 0; byte < 4; ++byte) row.bytes.push_back(static_cast<std::byte>(value >> (8U * byte)));
            return row;
        };
        auto water_tables = tables; water_tables.land_movement_classes.front().passabilities.push_back("Water");
        auto water_inputs = static_inputs; water_inputs.common.tables = &water_tables;
        for (std::size_t byte = 0; byte < water_inputs.map.raw_passability.size(); byte += 4)
            water_inputs.map.raw_passability[byte] = static_cast<std::byte>(5); // Clear | explicit Water bit
        water_inputs.map.water_records.push_back({"1/257/0", 0, {field(0x16, 1), field(0x15, 0)}});
        auto& water_prop = water_inputs.static_tables.land_static_objects.front();
        water_prop.collision_bounds = units::CollisionBounds{{whole(-1), whole(-1), whole(-5)}, {whole(1), whole(1), whole(5)}};
        auto water_gates = static_gates; water_gates.unverified_passability_bits.push_back({"Water", 4});
        const auto equality = take(skirmish::build_land_start(fixture, water_inputs, water_gates));
        expect(!equality.content.land.occupations.front().primary_cells.empty(), "WLPA-09: water plus five equal to ground plus model Z extent contributes");
        water_prop.collision_bounds = units::CollisionBounds{{whole(-1), whole(-1), whole(-4)}, {whole(1), whole(1), whole(4)}};
        const auto submerged = take(skirmish::build_land_start(fixture, water_inputs, water_gates));
        expect(submerged.content.land.occupations.front().primary_cells.empty(), "WLPA-09: strictly submerged obstacle samples do not contribute");
    }
    auto changed_gate = static_gates; changed_gate.unverified_static_objects.front().primary_passability = 4;
    expect(take(skirmish::build_land_start(fixture, static_inputs, changed_gate)).start.setup.content_identity
        != static_start.start.setup.content_identity, "static passability gates bind match identity");
    expect(authored_start.content.land.companies.front().members.front().locomotion.maximum_speed
        == Fixed::from_decimal("37.5").value(), "L3 overload builds authored profiles from loaded land tables");
    const std::array<std::string, 1> selected{company.id};
    // HC-01: stock and mod values from the loaded table override the retail initializer.
    for (const auto& [overlap, angle] : {std::pair{".15", "180"}, std::pair{"1", "90"}}) {
        auto authored_tables = tables;
        authored_tables.constants.scalars.push_back({"MinimumStoppedVsStoppedOverlapCoefficient", Fixed::from_decimal(overlap).value(), overlap});
        authored_tables.constants.scalars.push_back({"CloseEnoughAngleForMoveStart", Fixed::from_decimal(angle).value(), angle});
        const auto bound = take(skirmish::build_land_bindings(authored_tables, selected, authored_inputs));
        expect(bound.land.contacts.stopped_overlap == Fixed::from_decimal(overlap).value(), "HC-01: land overlap reads GameConstants");
        expect(bound.land.companies.front().members.front().locomotion.close_enough_angle
            == sim::math::divide(Fixed::from_decimal(angle).value(), whole(360)).value(),
            "HC-01: land move angle reads GameConstants");
    }
    compare(fixture, inputs, take(skirmish::build_land_bindings(tables, selected, authored_inputs)));
    // LC-02/06: fail creation of the non-team first member. The first survivor forms
    // a team and must use the converted team speed, never its raw frame-unit value.
    auto partial_tables = tables;
    partial_tables.land_companies.front().members.front().create_team = false;
    partial_tables.land_companies.front().members.front().max_speed = whole(5);
    auto partial_inputs = inputs; partial_inputs.common.tables = &partial_tables;
    auto partial_bindings = take(skirmish::build_land_bindings(partial_tables, selected, authored_inputs));
    partial_bindings.land.companies.front().members.front().type = 0;
    const auto partial_start = take(skirmish::build_land_start(fixture, partial_inputs, partial_bindings));
    const auto partial_session = take(TacticalSession::create(partial_start.start.setup, partial_start.content));
    expect(partial_session.land_movement()->members().size() == 2
        && std::all_of(partial_session.land_movement()->squads().begin(), partial_session.land_movement()->squads().end(),
            [](const auto& squad) { return squad.maximum_speed == Fixed::from_decimal("37.5").value(); }),
        "LC-02/06: first created team-forming survivor uses converted team maximum speed");
    partial_bindings.land.companies.front().effective_team_max_speed.reset();
    expect(!skirmish::build_land_start(fixture, partial_inputs, partial_bindings),
        "a team-forming first survivor refuses an explicit binding without converted team speed");
    compare(fixture, inputs, bindings);
    auto built = take(skirmish::build_land_start(fixture, inputs, bindings));
    {
        // AB-45: the old record is internally valid. Only the mounted adapter identity changed.
        auto changed = bindings;
        changed.identity[0] ^= 1;
        const auto mounted = take(skirmish::build_land_start(fixture, inputs, changed));
        TacticalReplay record; record.setup = built.start.setup; record.final_tick_count = 1;
        const auto parsed = take(parse_replay(take(write_replay(record))));
        expect(take(platform::headless_tick_hashes(parsed, built.content)).size() == 1,
            "direct land playback accepts the matching mounted content");
        const auto refused = platform::headless_tick_hashes(parsed, mounted.content);
        constexpr std::string_view reason =
            "This land battle recording cannot be played because the current land battle data differs from the recorded data. (land-content)";
        expect(!refused && refused.error().code == sim::match_identity_mismatch_code
            && refused.error().message == reason,
            "direct land playback explains the data difference and retains the technical name");
        const auto live = platform::LiveSession::start(parsed, mounted.content, {});
        expect(!live && live.error().code == sim::match_identity_mismatch_code
            && live.error().message == reason,
            "live playback reports the same land identity refusal");
    }
    auto chosen_inputs = inputs;
    chosen_inputs.common.land_victory_condition = VictoryCondition::enemy_hq_destroyed;
    const auto chosen = take(skirmish::build_land_start(fixture, chosen_inputs, bindings));
    expect(chosen.start.victory_condition == VictoryCondition::enemy_hq_destroyed
        && chosen.content.victory.condition == VictoryCondition::enemy_hq_destroyed,
        "land start installs the authored condition");
    const auto mismatch = sim::describe_mismatch(built.start.identity, chosen.start.identity);
    expect(mismatch && mismatch->message.ends_with("land-victory") && chosen.start.setup.match_identity == chosen.start.identity,
        "the effective land victory condition participates in setup agreement");
    expect(built.start.removed.size() == 2 && built.start.units.size() == 5 && built.start.setup.units.size() == 2,
        "WLEN-53 playable placements removed; neutral, missing-player decoration and out-of-range owner retained in census");
    expect(built.content.economy.players[0].population_cap == 11 && built.content.economy.players[0].start_tech == 1,
        "LC-46 curve uses controllable players; WLEN-54 tech starts at one");
    bindings.last_known_capacity[1] = 3;
    built = take(skirmish::build_land_start(fixture, inputs, bindings));
    expect(built.content.economy.players[0].population_cap == 3, "last-known capacity clamps faction cap");
    auto missing = bindings; missing.land.companies.clear();
    expect(!skirmish::build_land_start(fixture, inputs, missing), "missing effective company binding is refused");
    auto disagree = bindings; disagree.land.companies[0].company.members[0].type = "wrong-member";
    expect(!skirmish::build_land_start(fixture, inputs, disagree), "binding must match loaded L2 company plan");
    auto space = inputs; space.map.kind = assets::MapKind::space;
    expect(!skirmish::build_land_start(fixture, space, bindings), "land builder refuses space");
    auto bad_tech = fixture;
    bad_tech.match = inputs.common.match_defaults; bad_tech.match->max_tech = 0;
    const auto refused_tech = skirmish::build_land_start(bad_tech, inputs, bindings);
    expect(!refused_tech && refused_tech.error().code == skirmish::diagnostic_codes::input,
        "an invalid authored maximum tech is refused without clamping");
    // One-switch vehicles-only start: the switch off leaves every start unchanged; on, human slots take the vehicle set.
    {
        const auto vehicle_company = [](std::string id) {
            units::LandCompany row; row.id = std::move(id); row.team_locomotor = "TEAM_LOCOMOTOR";
            units::LandCompanyMember tank; tank.type = row.id + "_Member"; tank.kind = units::LandObjectKind::vehicle;
            units::LandLocomotionData data; data.collision_class = units::LandCollisionGroup::vehicle;
            row.members = {tank}; row.locomotion = {data};
            return row;
        };
        const auto stock = skirmish::land_vehicle_start_forces("Rebel");
        expect(stock.size() == 2 && !skirmish::land_vehicle_start_forces("empire").empty()
            && !skirmish::land_vehicle_start_forces("Underworld").empty() && skirmish::land_vehicle_start_forces("Mod_Dawn").empty(),
            "stock factions have a vehicle set; a mod faction has none");
        expect(skirmish::is_land_vehicle_company(vehicle_company("Rebel_Light_Tank_Brigade"))
            && !skirmish::is_land_vehicle_company(company), "a generic-team vehicle company qualifies; an infantry container company does not");
        auto giant = vehicle_company("giant"); giant.locomotion[0].collision_class = units::LandCollisionGroup::giant_vehicle;
        auto flying = vehicle_company("flying"); flying.locomotion[0].collision_class = units::LandCollisionGroup::none;
        auto team = vehicle_company("team"); team.team_locomotor = "LAND_TEAM_CONTAINER_LOCOMOTOR";
        auto mixed = vehicle_company("mixed"); mixed.members.push_back(mixed.members[0]);
        mixed.locomotion.push_back(mixed.locomotion[0]); mixed.locomotion[1].collision_class = units::LandCollisionGroup::infantry;
        expect(skirmish::is_land_vehicle_company(giant) && !skirmish::is_land_vehicle_company(flying)
            && !skirmish::is_land_vehicle_company(team) && !skirmish::is_land_vehicle_company(mixed)
            && !skirmish::is_land_vehicle_company(units::LandCompany{}), "vehicle teams need the generic locomotor and vehicle collision classes");
        auto independent = vehicle_company("independent");
        independent.team_locomotor.clear();
        independent.members.front().locomotor = "WALK_LOCOMOTOR";
        independent.members.push_back(independent.members.front());
        independent.locomotion.push_back(independent.locomotion.front());
        expect(skirmish::is_land_vehicle_company(independent), "independent ground vehicles need no team profile");
        auto invalid_vehicle = independent;
        invalid_vehicle.members.back().create_team = true;
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "a potential team creator requires the team locomotor");
        invalid_vehicle = independent; invalid_vehicle.team_type = "Unresolved";
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "an unresolved team is not independent");
        invalid_vehicle = independent; invalid_vehicle.direct_object = true;
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "a direct object cannot replace a vehicle roster");
        invalid_vehicle = independent; invalid_vehicle.members.back().kind = units::LandObjectKind::infantry;
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "vehicle collision alone cannot admit infantry");
        invalid_vehicle = independent; invalid_vehicle.members.back().locomotor.clear();
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "every independent member needs ground locomotion");
        invalid_vehicle.members.back().locomotor = "FLY_LOCOMOTOR";
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "air movement fails even with vehicle collision");
        invalid_vehicle = independent; invalid_vehicle.locomotion.back().collision_class = units::LandCollisionGroup::none;
        expect(!skirmish::is_land_vehicle_company(invalid_vehicle), "independent vehicles still require vehicle collision");
        independent.locomotion.pop_back();
        expect(!skirmish::is_land_vehicle_company(independent), "missing member locomotion is refused");
        auto switched = inputs;
        skirmish::set_land_vehicles_only(switched, true);
        expect(switched.human_vehicles_only && switched.factions[0].vehicle_forces.empty(), "a mod faction gets no vehicle set");
        skirmish::set_land_vehicles_only(switched, false);
        expect(!switched.human_vehicles_only, "turning the switch off clears it");
        const auto plain = take(skirmish::build_land_start(fixture, inputs, bindings));
        auto off = inputs; off.factions[0].vehicle_forces = {"Mod_Aurora_Company"};
        const auto off_start = take(skirmish::build_land_start(fixture, off, bindings));
        expect(off_start.start.setup.units.size() == plain.start.setup.units.size(), "with the switch off the forces are unchanged");
        auto on = off; on.human_vehicles_only = true; on.factions[0].vehicle_forces = {"Mod_Aurora_Company"};
        expect(!skirmish::build_land_start(fixture, on, bindings), "an infantry company in the vehicle set is refused");
        auto fallback = inputs; fallback.human_vehicles_only = true;
        const auto fallback_start = take(skirmish::build_land_start(fixture, fallback, bindings));
        expect(fallback_start.start.setup.units.size() == plain.start.setup.units.size()
            && std::any_of(fallback_start.notes.begin(), fallback_start.notes.end(), [](const auto& note) { return note.find("vehicles-only") != std::string::npos; }),
            "a faction without a vehicle set keeps its defaults and says so");
        auto no_free = on; fixture.match = inputs.common.match_defaults; fixture.match->free_starting_units = false;
        expect(static_cast<bool>(skirmish::build_land_start(fixture, no_free, bindings)), "with free starting units off the vehicle set is not consulted");
        fixture.match.reset();
    }
    auto absent_forces = inputs;
    absent_forces.factions[0].forces.clear(); absent_forces.factions[0].forces_authored = false;
    const auto empty_start = take(skirmish::build_land_start(fixture, absent_forces, bindings));
    expect(std::any_of(empty_start.notes.begin(), empty_start.notes.end(), [](const auto& note) { return note.find("Mod_Dawn") != std::string::npos; })
        && empty_start.start.setup.units.size() == 1, "missing optional forces is explicitly reported with no default companies");
    absent_forces.factions[0].forces_authored = true;
    const auto empty_authored = take(skirmish::build_land_start(fixture, absent_forces, bindings));
    expect(std::none_of(empty_authored.notes.begin(), empty_authored.notes.end(), [](const auto& note) { return note.find("Mod_Dawn") != std::string::npos; }),
        "authored empty forces differs from absent forces");
    {   // #13249: every selected faction authors an empty list. The start takes the ordinary authored path and the battle runs on.
        auto bare_tables = tables; bare_tables.land_companies.clear();
        auto bare = inputs; bare.common.tables = &bare_tables;
        for (auto& faction : bare.factions) { faction.forces.clear(); faction.forces_authored = true; }
        const auto none = take(skirmish::build_land_start(fixture, bare, adapter_inputs(bare_tables)));
        expect(std::none_of(none.start.units.begin(), none.start.units.end(),
                [](const auto& unit) { return unit.role == skirmish::UnitRole::free_unit; }) && none.start.setup.free_garrisons.empty(),
            "a start whose factions author no companies has no free unit and no garrison refill");
        auto battle = take(TacticalSession::create(none.start.setup, none.content));
        for (int tick = 0; tick < 60; ++tick) take(battle.step(sim::InlineExecutor{}));
        expect(!battle.outcome(), "a battle that starts without companies does not end by itself");
    }
    auto too_few = inputs;
    std::erase_if(too_few.common.placements, [](const auto& p) { return p.type == "Team_01_Spawn_Point_Marker"; });
    expect(!skirmish::build_land_start(fixture, too_few, bindings), "missing team spawn markers is refused");
    auto tilted = inputs;
    tilted.common.placements[3].orientation_degrees->x = whole(1);
    expect(!skirmish::build_land_start(fixture, tilted, bindings), "tilted selected spawn marker is refused");
    // #3207 G1-c (WLAI-56): a lobby AI's land difficulty reaches the durability scales and the economy account; humans and
    // Normal slots stay neutral. The fixture adjustments are synthetic; the multipliers are read from them.
    {
        std::map<std::string, std::string, std::less<>> xml;
        xml["data/xml/difficultyadjustments.xml"] = R"(<Difficulty_Adjustments>
<Difficulty_Adjustment Name="Mod_Hard"><Credit_Multiplier>1.25</Credit_Multiplier><Land_Build_Time_Multiplier>0.5</Land_Build_Time_Multiplier>
<Damage_Multiplier>1.5</Damage_Multiplier><Health_Multiplier>0.5</Health_Multiplier><Shield_Multiplier>0.25</Shield_Multiplier></Difficulty_Adjustment>
<Difficulty_Adjustment Name="Mod_Normal"><Credit_Multiplier>1.0</Credit_Multiplier></Difficulty_Adjustment>
</Difficulty_Adjustments>)";
        xml["data/xml/ai/players/dusk.xml"] = R"(<AIPlayerType><Name>Mod_Dusk_AI</Name><Difficulty_Adjustments>
<Normal>Mod_Normal</Normal><Hard>Mod_Hard</Hard></Difficulty_Adjustments></AIPlayerType>)";
        auto table = script::foc::AiDifficultyTable::load(xml);
        expect(static_cast<bool>(table), "G1-c: the fixture difficulty table loads");
        if (table) {
            auto ai_inputs = inputs;
            ai_inputs.common.difficulty = std::make_shared<const script::foc::AiDifficultyTable>(std::move(table).value());
            ai_inputs.common.factions[1].basic_ai = "Mod_Dusk_AI";
            const Fixed one = Fixed::from_raw(Fixed::scale);
            const auto ai_fixture = [&](const AiLevel level) {
                auto copy = fixture;
                copy.slots[1].human = false; copy.slots[1].difficulty = level;
                return copy;
            };
            const auto normal = take(skirmish::build_land_start(ai_fixture(AiLevel::normal), ai_inputs, bindings));
            const auto humans = take(skirmish::build_land_start(fixture, ai_inputs, bindings));
            {   // AB-45: humans are armed by default; only the slot that turned the preference off gets the player flag.
                auto choices = fixture; choices.slots[1].abilities_autofire = false;
                const auto mixed = take(skirmish::build_land_start(choices, ai_inputs, bindings));
                const auto flag = [](const auto& start, const std::size_t index) {
                    return (start.start.setup.players[index].flags & player_flag_manual_abilities) != 0U;
                };
                expect(mixed.content.abilities.humans == std::vector<PlayerId>{1, 2}
                    && mixed.content.abilities.autofire_defaults == std::vector<PlayerId>{1, 2}
                    && !flag(mixed, 0) && flag(mixed, 1) && !flag(humans, 0) && !flag(humans, 1),
                    "AB-45: a land start carries each human's own autofire preference");
                auto unattended = ai_fixture(AiLevel::normal); unattended.slots[1].abilities_autofire = false;
                const auto ai_start = take(skirmish::build_land_start(unattended, ai_inputs, bindings));
                expect(ai_start.content.abilities.humans == std::vector<PlayerId>{1} && !flag(ai_start, 1),
                    "AB-45: an AI land player takes no autofire preference");
            }
            for (const auto* start : {&normal, &humans}) {
                const bool menu = start == &humans;
                const PlayerId local = menu ? 2U : 1U;
                const auto& victory = start->content.victory;
                expect(victory.humans == (menu ? std::vector<PlayerId>{1, 2} : std::vector<PlayerId>{1})
                    && victory.controlled_players == std::vector<PlayerId>{1, 2},
                    "land start preserves human and unattended lobby rows for quit without SKSU");
                expect(start->content.abilities.humans == victory.humans, "AB-40: the land start names the players a person commands");
                auto game = take(TacticalSession::create(start->start.setup, start->content));
                if (!menu) expect(!game.submit({{0, 2, 0}, {}, QuitPayload{}}), "an AI cannot quit a land start");
                expect(game.submit({{0, local, 0}, {}, QuitPayload{}}).has_value(), "a human can quit the built land start");
                const auto frame = take(game.step(sim::InlineExecutor{}));
                expect(frame.snapshot->outcome() == BattleOutcome{VictoryCondition::intentional_quit,
                    menu ? 1U : 2U, menu ? 0U : 1U, 0, sim::invalid_entity_id, 1},
                    "land quit selects the opposing lobby player and team, including team zero");
            }
            const auto controller_mismatch = sim::describe_mismatch(humans.start.identity, normal.start.identity);
            expect(controller_mismatch && controller_mismatch->message.ends_with("land-victory"),
                "a Normal AI cannot substitute for an agreed human with the same difficulty scales");
            expect(normal.content.durability.difficulty.empty() && normal.content.economy.players[1].credit_multiplier == one
                && normal.content.economy.players[1].ai_build_time_multiplier == one,
                "G1-c: a Normal land AI keeps neutral scales");
            const auto hard = take(skirmish::build_land_start(ai_fixture(AiLevel::hard), ai_inputs, bindings));
            const auto& scales = hard.content.durability.difficulty;
            expect(scales.size() == 1 && scales[0].player == 2 && scales[0].health == Fixed::from_ratio(1, 2).value()
                && scales[0].shield == Fixed::from_ratio(1, 4).value() && scales[0].damage == Fixed::from_ratio(3, 2).value(),
                "G1-c: a Hard land AI binds health, shield and damage scales for its seat only");
            expect(hard.content.economy.players[1].credit_multiplier == Fixed::from_ratio(5, 4).value()
                && hard.content.economy.players[1].ai_build_time_multiplier == Fixed::from_ratio(1, 2).value()
                && hard.content.economy.players[0].credit_multiplier == one && hard.content.economy.players[0].ai_build_time_multiplier == one,
                "G1-c: a Hard land AI carries credit and land build-time multipliers, the human stays neutral");
            const auto repeated = take(skirmish::build_land_start(ai_fixture(AiLevel::hard), ai_inputs, bindings));
            expect(repeated.start.identity.sha256 == hard.start.identity.sha256, "G1-c: the land difficulty binding is deterministic");
            auto no_table = ai_inputs; no_table.common.difficulty.reset();
            const auto plain = take(skirmish::build_land_start(ai_fixture(AiLevel::hard), no_table, bindings));
            expect(plain.content.durability.difficulty.empty() && plain.start.identity.sha256 != hard.start.identity.sha256,
                "G1-c: no mounted difficulty table leaves the land start neutral, and the applied scales bind into its identity");
        }
    }
    bindings.identity = {};
    expect(!skirmish::build_land_start(fixture, inputs, bindings), "effective content identity is required");
}

void live_stock_move(const vfs::Vfs&, const data::Catalog&, scene::VfsAssetCache&);
struct TurningResult {
    std::vector<std::uint8_t> state;
    Fixed parent_distance, minimum_member_progress;
    bool operator==(const TurningResult&) const = default;
};

TurningResult turning_move(const skirmish::LandStart& built, const sim::PartitionExecutor& executor,
    bool naboo, bool restore, bool trace, bool verify_replay, bool repulsion = true) {
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    const_cast<LandMovement*>(session.land_movement())->set_straggler_repulsion(repulsion);
    const auto squads = session.land_movement()->squads();
    std::vector<UnitState> own;
    for (const auto& unit : built.start.setup.units)
        if (unit.owner == 1 && std::any_of(squads.begin(), squads.end(),
            [&](const auto& squad) { return squad.object == unit.entity_id; })) own.push_back(unit);
    if (own.size() < 2) throw std::runtime_error("turning reproduction needs two authored human companies");
    const auto root = own[naboo ? 1U : 0U].entity_id;
    const auto selected = std::find_if(squads.begin(), squads.end(), [&](const auto& s) { return s.object == root; });
    if (selected == squads.end()) throw std::runtime_error("turning reproduction has no moving squad");
    const auto before = selected->position;
    // #4840 (issuecomment-6380227902) tracked 1103 in the first ordered company.
    // Counting point objects and pad children no longer reproduces that identity.
    // Follow every soldier of the ordered company across the checkpoint instead.
    std::map<sim::EntityId, sim::math::Vec2> member_starts;
    if (!naboo) {
        const auto index = static_cast<std::size_t>(selected - squads.begin());
        for (const auto& member : session.land_movement()->members())
            if (member.squad == index) member_starts.emplace(member.object, member.position);
        if (member_starts.size() != 5) throw std::runtime_error("#4840 Dantooine needs the five soldiers of the first company");
    }
    const auto target = naboo ? own[0].position : sim::math::Vec3{before.x, before.y, {}};
    const auto destination = sim::math::Vec3{Fixed::from_raw(target.x.raw() + (naboo ? 100 : 40) * Fixed::scale), target.y, {}};
    take(session.submit({{naboo ? 11U : 0U, 1, 0}, {root}, MovePayload{destination}}));
    if (naboo) take(session.submit({{111, 1, 1}, {root}, StopPayload{}}));
    for (int tick = 0; tick < 150; ++tick) {
        take(session.step(executor));
        if (restore && tick == 49) {
            const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(built.start.setup.content_identity)));
            auto loaded = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(built.start.setup.content_identity),
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, built.content); }, executor));
            expect(loaded.session.canonical_state_bytes() == session.canonical_state_bytes(), "turning contact checkpoint restores exactly");
            session = std::move(loaded.session);
            const_cast<LandMovement*>(session.land_movement())->set_straggler_repulsion(repulsion);
        }
        if (trace && ((!naboo && tick < 11) || tick == 11 || tick == 49 || tick >= 139)) {
            const auto* motion = session.land_movement();
            const auto s = std::find_if(motion->squads().begin(), motion->squads().end(), [&](const auto& row) { return row.object == root; });
            const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
            std::cout << "turning map=" << (naboo ? "Naboo" : "Dantooine") << " tick=" << tick + 1 << " root=" << root
                << " position=" << real(s->position.x) << ',' << real(s->position.y) << " speed=" << real(s->speed)
                << " temporary=" << s->temporary_first << " facing=" << real(s->facing)
                << " rear=" << real(s->rear_extent) << " maximum=" << real(s->maximum_speed) << '\n';
            const auto index = static_cast<std::size_t>(s - motion->squads().begin());
            for (const auto& member : motion->members()) if (member.squad == index) std::cout << " member=" << member.object
                << " position=" << real(member.position.x) << ',' << real(member.position.y) << " lock=" << member.collision_lock
                << " facing=" << real(member.facing) << " speed=" << real(member.speed) << " assigned=" << real(member.assigned_speed)
                << " collision=" << real(member.collision_speed) << " state=" << static_cast<int>(member.state)
                << " terrain=" << member.terrain_blocked << " radius=" << real(member.profile.radius)
                << " maximum=" << real(member.profile.maximum_speed) << " turn=" << real(member.profile.turn_rate) << '\n';
            for (const auto& contact : motion->contacts()) {
                const auto touches = [&](sim::EntityId id) {
                    if (id == root) return true; // Formation contacts belong to the container.
                    return std::any_of(motion->members().begin(), motion->members().end(),
                        [&](const auto& member) { return member.object == id && member.squad == index; });
                };
                if (!touches(contact.first) && !touches(contact.second)) continue;
                std::cout << " contact=" << contact.first << ',' << contact.second << " kind=" << static_cast<int>(contact.kind)
                    << " state=" << static_cast<int>(contact.state) << " stopped=" << contact.first_stopped << ',' << contact.second_stopped
                    << " limit=" << (contact.first_speed_limit ? real(*contact.first_speed_limit) : -1.0) << ','
                    << (contact.second_speed_limit ? real(*contact.second_speed_limit) : -1.0) << '\n';
                for (const auto& peer : motion->members()) if (peer.squad != index
                    && (peer.object == contact.first || peer.object == contact.second))
                    std::cout << " peer=" << peer.object << " position=" << real(peer.position.x) << ',' << real(peer.position.y)
                        << " radius=" << real(peer.profile.radius) << '\n';
            }
        }
    }
    const auto final_squads = session.land_movement()->squads();
    const auto final = std::find_if(final_squads.begin(), final_squads.end(), [&](const auto& s) { return s.object == root; });
    Fixed distance;
    const bool measured = final != final_squads.end() && sim::math::try_length(
        {Fixed::from_raw(final->position.x.raw() - before.x.raw()), Fixed::from_raw(final->position.y.raw() - before.y.raw())}, distance);
    std::optional<Fixed> minimum_progress;
    if (naboo) {
        expect(measured && distance > whole(10), "stock turning squad moves more than ten units within 150 ticks beside idle companies");
    } else {
        expect(measured && distance > whole(10), "#4840 Dantooine parent moves more than ten units within 150 ticks");
        const auto members = session.land_movement()->members();
        const auto index = static_cast<std::size_t>(final - final_squads.begin());
        for (const auto& [id, start] : member_starts) {
            const auto member = std::find_if(members.begin(), members.end(), [&](const auto& m) { return m.object == id; });
            Fixed progress;
            const bool tracked = member != members.end() && member->squad == index && sim::math::try_length(
                {Fixed::from_raw(member->position.x.raw() - start.x.raw()),
                 Fixed::from_raw(member->position.y.raw() - start.y.raw())}, progress);
            expect(tracked, "#4840 Dantooine soldier remains in the ordered company with measurable progress");
            if (!tracked) continue;
            if (trace) std::cout << "#4840 Dantooine root=" << root << " member=" << id
                << " progress=" << static_cast<double>(progress.raw()) / Fixed::scale << '\n';
            expect(progress > whole(10), "#4840 each Dantooine soldier moves more than ten units within 150 ticks");
            if (!minimum_progress || progress < *minimum_progress) minimum_progress = progress;
        }
        for (const auto& m : members) if (m.squad == index)
            expect(m.collision_lock == 0 && !m.terrain_blocked, "#4840 Dantooine company has no collision lock or terrain block");
    }
    if (verify_replay) {
        auto replay = take(TacticalSession::from_replay(take(parse_replay(take(write_replay(session.record())))), built.content));
        const_cast<LandMovement*>(replay.land_movement())->set_straggler_repulsion(repulsion);
        for (int tick = 0; tick < 150; ++tick) take(replay.step(executor));
        expect(replay.canonical_state_bytes() == session.canonical_state_bytes(), "stock turning move replay matches uninterrupted state");
    }
    return {session.canonical_state_bytes(), distance, minimum_progress.value_or(Fixed{})};
}

void compare_turning(const skirmish::LandStart& built, bool naboo) {
    sim::InlineExecutor serial;
    // Replay one uninterrupted witness per map; all worker/restore runs compare
    // against those same complete bytes without replaying the identical leg again.
    const auto baseline = turning_move(built, serial, naboo, false, true, true);
    if (!naboo) {
        const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
        std::cout << "strict #4840 Dantooine: minimum member progress=" << real(baseline.minimum_member_progress)
            << " parent=" << real(baseline.parent_distance) << '\n';
    }
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        platform::ThreadWorkerAdapter executor(workers);
        const auto result = turning_move(built, executor, naboo, true, false, false);
        expect(result == baseline, "stock turning contact equals at 1/2/4/8 workers");
        test_support::ReverseOrderExecutor reversed(workers);
        const auto reverse = turning_move(built, reversed, naboo, true, false, false);
        expect(reverse == baseline, "stock turning contact equals with reverse partitions");
    }
}

void naboo_turning_move(const vfs::Vfs& filesystem, const data::Catalog& catalog, scene::VfsAssetCache& cache) {
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_naboo.ted";
    fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
    units::UnitTables empty;
    const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty));
    fixture.map_sha256 = discovered.common.map_sha256;
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    std::set<std::string> requested;
    for (const auto& faction : discovered.factions) requested.insert(faction.forces.begin(), faction.forces.end());
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    const auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    auto gates = adapter_inputs(tables);
    gates.last_known_capacity = {{1, 50}, {2, 50}};
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    compare_turning(built, true);
    // LS shoot PR 1: the stock companies' combat and durability rows ride in the content, deterministically.
    const auto repeated = take(skirmish::build_land_start(fixture, inputs, gates));
    expect(!built.content.combat.profiles.empty() && !built.content.durability.profiles.empty(),
        "stock land start binds the land types' combat and durability rows");
    expect(built.content.combat == repeated.content.combat && built.start.setup.content_identity == repeated.start.setup.content_identity
            && built.start.identity == repeated.start.identity,
        "stock land start with combat content builds deterministically");
    const auto domain = std::find_if(built.start.identity.domains.begin(), built.start.identity.domains.end(),
        [](const auto& row) { return row.name == "land-content"; });
    expect(domain != built.start.identity.domains.end() && domain->version == 5,
        "the land-content identity domain is version 5 with active combat, the land fog grid and the static sensor rows");
}

// LC-44..53 (#5894): the reinforcement points the stock land maps author reach the start through the loader, as data.
void reinforcement_points(const vfs::Vfs& filesystem, const data::Catalog& catalog, scene::VfsAssetCache& cache,
    const std::vector<skirmish::SetupMap>& maps) {
    std::size_t maps_with_points{}, chosen_count{};
    const skirmish::SetupMap* chosen = nullptr;
    for (const auto& map : maps) {
        if (!map.unavailable.empty() || map.teams.size() < 2) continue;
        skirmish::Fixture fixture; fixture.map = map.path;
        fixture.slots = {{1, "Rebel", map.teams[0].team, true, {}}, {2, "Empire", map.teams[1].team, true, {}}};
        units::UnitTables empty;
        const auto discovered = skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty);
        if (!discovered) continue;
        std::size_t authored{};
        for (const auto& placement : discovered.value().common.placements) {
            // The placement flag comes from the type's own Behavior list; stock points are Marker objects.
            if (!placement.reinforcement_point) continue;
            const auto& rows = discovered.value().static_tables.land_static_objects;
            const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return core::iequals(value.id, placement.type); });
            expect(row != rows.end() && row->reinforcement_point, "every placed reinforcement point has a loaded static row");
            ++authored;
        }
        if (authored == 0) continue;
        ++maps_with_points;
        if (chosen == nullptr) { chosen = &map; chosen_count = authored; }
    }
    std::cout << "stock land maps with authored reinforcement points: " << maps_with_points << "\n";
    expect(maps_with_points > 0, "the stock land maps author reinforcement points (placed objects with the REINFORCEMENT_POINT behaviour)");
    if (chosen == nullptr) return;
    skirmish::Fixture fixture; fixture.map = chosen->path;
    fixture.slots = {{1, "Rebel", chosen->teams[0].team, true, {}}, {2, "Empire", chosen->teams[1].team, true, {}}};
    units::UnitTables empty;
    const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty));
    fixture.map_sha256 = discovered.common.map_sha256;
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    std::set<std::string> requested;
    for (const auto& faction : discovered.factions) requested.insert(faction.forces.begin(), faction.forces.end());
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    const auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    auto gates = adapter_inputs(tables);
    gates.last_known_capacity = {{1, 50}, {2, 50}};
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    const auto& land = built.content.land;
    const auto is_point = [&](TypeId type) { return std::binary_search(land.point_objects.begin(), land.point_objects.end(), type); };
    const auto placed = static_cast<std::size_t>(std::count_if(built.start.setup.units.begin(), built.start.setup.units.end(),
        [&](const auto& unit) { return is_point(unit.type_id); }));
    expect(placed >= chosen_count, "every reinforcement point the map places is a unit of the land start");
    expect(land.reinforcement.enabled && land.reinforcement.multiplayer && land.reinforcement.caps.size() == 2
            && !land.reinforcement.points.empty() && !land.reinforcement.capacities.empty(),
        "the land start carries the enabling radii, the capacities and one company cap per seat");
    expect(std::all_of(land.reinforcement.points.begin(), land.reinforcement.points.end(), [](const auto& row) { return row.enabling_radius.raw() > 0; }),
        "every enabling row names a positive authored radius");
    expect(built.content.economy.pads.neutral != 0
            && std::any_of(built.content.economy.pads.capture.begin(), built.content.economy.pads.capture.end(), [&](const auto& row) {
                   return is_point(row.type) && row.captures; })
            && std::all_of(built.content.economy.pads.capture.begin(), built.content.economy.pads.capture.end(), [&](const auto& row) {
                   return !row.captures || (row.radius.raw() > 0 && row.transition_seconds.raw() > 0 && !row.affiliation.empty()); }),
        "the capturable points carry their authored capture profile against the declared neutral player");
    // The session runs: the pass over the points and the roster is equal at 1 and at 8 workers.
    const sim::InlineExecutor serial;
    auto reference = take(TacticalSession::create(built.start.setup, built.content));
    for (int i = 0; i < 90; ++i) take(reference.step(serial));
    platform::ThreadWorkerAdapter threads(8);
    auto parallel = take(TacticalSession::create(built.start.setup, built.content));
    for (int i = 0; i < 90; ++i) take(parallel.step(threads));
    expect(parallel.canonical_state_bytes() == reference.canonical_state_bytes() && !reference.pads().empty(),
        "a stock land battle with reinforcement points steps to one state at 1 and 8 workers and registers the points as pads");
    std::cout << "stock land reinforcement points: map=" << chosen->path << " authored=" << chosen_count << " placed=" << placed << "\n";
}

// #3776 L3 witness: the setup screen's selection becomes land FixtureOptions, and those options build the land start.
void setup_to_land_start(const vfs::Vfs& filesystem, const data::Catalog& catalog, scene::VfsAssetCache& cache,
    const std::vector<skirmish::SetupMap>& maps) {
    const auto map = std::find_if(maps.begin(), maps.end(), [](const auto& entry) {
        return entry.path.find("_mp_land_naboo") != std::string::npos && entry.unavailable.empty() && entry.teams.size() >= 2;
    });
    expect(map != maps.end(), "setup lists the stock Naboo land map");
    if (map == maps.end()) return;
    expect(map->domain == BattleDomain::land, "a land_setup_maps entry carries the land domain");
    skirmish::SetupSelection selection;
    selection.map = map->path;
    selection.slots = {{1, "Rebel", map->teams[0].team, true, {}}, {2, "Empire", map->teams[1].team, false, {}}};
    selection.slots[1].difficulty = AiLevel::hard;
    const auto options = take(skirmish::setup_options(selection, maps));
    expect(options.domain == BattleDomain::land, "the setup options carry the land domain");
    expect(options.slots && options.slots->size() == 2 && options.slots->at(0).human && options.slots->at(1).human
            && options.slots->at(1).difficulty == AiLevel{},
        "land has no AI seats: every occupied row is an unattended human seat");
    expect(!skirmish::fixture_from_options(options, filesystem, catalog),
        "the space/network fixture path refuses a land setup by name");
    skirmish::Fixture fixture;
    fixture.map = *options.map; fixture.slots = *options.slots; fixture.seed = options.seed.value_or(0); fixture.match = options.match;
    units::UnitTables empty;
    const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty));
    fixture.map_sha256 = discovered.common.map_sha256;
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    std::set<std::string> requested;
    for (const auto& faction : discovered.factions) requested.insert(faction.forces.begin(), faction.forces.end());
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    const auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    auto gates = adapter_inputs(tables);
    gates.last_known_capacity = {{1, 50}, {2, 50}};
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    // The start also carries the map's non-seat players (the neutral owner and any hostile or passive
    // owner the TED places props or units for); only the lobby seats are commandable.
    std::vector<sim::tactical::PlayerId> seats;
    for (const auto& player : built.start.setup.players)
        if (player.commandable()) seats.push_back(player.player_id);
    std::sort(seats.begin(), seats.end());
    expect(built.start.setup.domain == BattleDomain::land && seats == std::vector<sim::tactical::PlayerId>{1, 2},
        "setup options start a two-seat land battle");
    if (seats != std::vector<sim::tactical::PlayerId>{1, 2})
        std::cout << "land setup start: domain=" << static_cast<int>(built.start.setup.domain)
                  << " players=" << built.start.setup.players.size() << " commandable=" << seats.size() << "\n";
}

// One line per list entry; the frozen golden (tests/skirmish/fixtures/land-list-stock.sha256) is the sha256 of these lines,
// recorded from main before the facts store existed (d009bb47d).
std::string land_row(const skirmish::SetupMap& map) {
    std::string row = map.path + "|" + map.name + "|" + map.display_name + "|" + map.unavailable + "|"
        + map.context_name.value_or("") + "|" + std::to_string(static_cast<int>(map.domain));
    for (const auto& team : map.teams) {
        row += "|T" + std::to_string(team.team) + ":" + (team.spawn_capacity ? std::to_string(*team.spawn_capacity) : std::string("-"));
        for (const auto& faction : team.factions) row += "," + faction;
    }
    return row;
}
std::string land_row_hash(const skirmish::SetupMap& map) {
    const auto row = land_row(map);
    return core::sha256_hex(std::span(reinterpret_cast<const std::uint8_t*>(row.data()), row.size()));
}

// The flag decides only the list: off is exactly setup_maps, on appends the land maps behind the space maps.
void domain_lists(const vfs::Vfs& filesystem, const data::Catalog& catalog, const std::filesystem::path& fixtures) {
    const skirmish::SetupMapQuery query;
    const auto space = take(skirmish::setup_maps(filesystem, catalog, query));
    const auto off = take(skirmish::setup_domain_maps(filesystem, catalog, query, false));
    expect(off.size() == space.size() && std::equal(off.begin(), off.end(), space.begin(), [](const auto& a, const auto& b) {
        return a.path == b.path && a.name == b.name && a.domain == BattleDomain::space && b.domain == BattleDomain::space;
    }), "flag off: the setup list is the unchanged space list");
    const auto on = take(skirmish::setup_domain_maps(filesystem, catalog, query, true));
    const auto land = take(skirmish::land_setup_maps(filesystem, catalog, query));
    expect(!land.empty() && on.size() == space.size() + land.size(), "flag on: the land maps follow the space maps");
    {
        // #10946: the setup list's land entries are pending; reading one gives the eager list's entry.
        const auto resolve = skirmish::land_setup_resolver(
            std::shared_ptr<const vfs::Vfs>(std::shared_ptr<const vfs::Vfs>(), &filesystem),
            std::shared_ptr<const data::Catalog>(std::shared_ptr<const data::Catalog>(), &catalog), nullptr);
        std::size_t with_starts = 0;
        for (std::size_t index = 0; index < land.size(); ++index) {
            auto map = on[space.size() + index];
            expect(map.pending && map.path == land[index].path && map.name == land[index].name
                    && map.context_name == land[index].context_name,
                "a setup list land entry is pending and named from its header");
            auto shown = map;
            skirmish::provisional_land_teams(shown, skirmish::setup_factions(catalog));
            resolve->resolve(map);
            // What the lobby shows before the read is what the read gives, so nothing jumps on a stock map. A map whose header
            // gives no starts gets its start icons with the read.
            expect(!map.unavailable.empty() || (std::equal(map.teams.begin(), map.teams.end(), shown.teams.begin(), shown.teams.end(),
                    [](const auto& a, const auto& b) { return a.team == b.team && a.factions == b.factions; })
                    && (!shown.metadata.start_positions || (map.metadata.start_positions
                        && map.metadata.start_positions->size() == shown.metadata.start_positions->size()))),
                ("a stock land map's teams are the ones shown before it is read: " + map.path).c_str());
            with_starts += shown.metadata.start_positions ? 1U : 0U;
            expect(!map.pending && land_row(map) == land_row(land[index])
                    && map.metadata.start_positions.has_value() == land[index].metadata.start_positions.has_value(),
                "a chosen land map's entry is the whole list's entry");
        }
        // Two installed maps (Honoghr, Utapau) put an embedded picture before their starts.
        expect(with_starts + 2 >= land.size(), "the headers of the stock land maps give their team starts");
    }
    {
        // The frozen pre-change list: every land entry (teams, factions, spawn capacity, unavailable, names, context) of the
        // stock land maps is the one main d009bb47d listed, and no map is missing or added.
        std::map<std::string, std::string> frozen;
        std::ifstream golden_file(fixtures / "land-list-stock.sha256");
        expect(golden_file.is_open(), "the frozen land list golden is present");
        for (std::string line; std::getline(golden_file, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto space_at = line.rfind(' ');
            if (space_at != std::string::npos) frozen[line.substr(0, space_at)] = line.substr(space_at + 1);
        }
        expect(frozen.size() == land.size(), "the frozen land list has exactly the listed land maps");
        for (const auto& map : land) {
            const auto row = frozen.find(map.path);
            const bool same_row = row != frozen.end() && row->second == land_row_hash(map);
            expect(same_row, "a land entry equals its frozen pre-change row");
            if (!same_row) std::cerr << "land entry differs from the frozen row: " << map.path << " | " << land_row(map) << std::endl;
        }
    }
    {
        // #6948: the land list builds the catalog's object-type index (one resolve of every game object) once for the whole
        // list, not once per map: the number of catalog resolves does not grow with the number of maps. Counts work, not time.
        namespace lp = eawr::core::load_profile;
        lp::Recording recording;
        lp::active = &recording;
        const auto counted = skirmish::land_setup_maps(filesystem, catalog, query, 1); // one worker: the recorder is per thread
        lp::active = nullptr;
        const auto resolves = recording.costs[static_cast<std::size_t>(lp::Phase::catalog_resolve)].calls;
        std::cout << "land list: " << land.size() << " land maps, " << resolves << " catalog resolves, "
                  << catalog.definitions().size() << " definitions" << std::endl;
        expect(static_cast<bool>(counted) && counted.value().size() == land.size(), "the counted land list is the same list");
        // Measured 42,872 for 24 stock land maps (5.7 x definitions): one index (about one resolve per game object) plus the per-map
        // static-type reads. The old path rebuilt the index (about one resolve per game object) for every decoded map.
        expect(resolves <= 8 * catalog.definitions().size(), "the land list resolves the catalog's objects a bounded number of times");
        // The header-prefix reject decides exactly as the whole-map decode did: the same maps, in the same order, with the
        // same entries.
        skirmish::SetupMapQuery whole = query;
        whole.read_whole_headers = true;
        const auto reference = take(skirmish::land_setup_maps(filesystem, catalog, whole));
        const auto same = [](const skirmish::SetupMap& a, const skirmish::SetupMap& b) {
            if (a.path != b.path || a.name != b.name || a.display_name != b.display_name || a.unavailable != b.unavailable
                || a.domain != b.domain || a.context_name != b.context_name || a.teams.size() != b.teams.size()) return false;
            for (std::size_t index = 0; index < a.teams.size(); ++index)
                if (a.teams[index].team != b.teams[index].team || a.teams[index].factions != b.teams[index].factions
                    || a.teams[index].spawn_capacity != b.teams[index].spawn_capacity) return false;
            return true;
        };
        expect(reference.size() == land.size() && std::equal(land.begin(), land.end(), reference.begin(), same),
            "the prefix-rejected land list is the whole-decode list (same maps, order and entries)");
        // The decode runs on workers and is merged in record order: one worker and eight give the same list.
        const auto serial = take(skirmish::land_setup_maps(filesystem, catalog, query, 1));
        const auto eight = take(skirmish::land_setup_maps(filesystem, catalog, query, 8));
        expect(serial.size() == land.size() && std::equal(serial.begin(), serial.end(), land.begin(), same)
            && eight.size() == land.size() && std::equal(eight.begin(), eight.end(), land.begin(), same),
            "one worker, eight workers and the default give the same land list");
        // #6948: the persistent facts. A list built with an empty store is the list built without one and stores one header and
        // one entry per land map; the next list is served from the store (nothing is put, every entry lookup hits) and is the same
        // list entry for entry, whatever the worker count; a query the stored headers reject needs no map at all.
        {
            setup_facts_test::MemoryFacts store;
            const auto cold = take(skirmish::land_setup_maps(filesystem, catalog, query, 4, &store));
            expect(cold.size() == land.size() && std::equal(cold.begin(), cold.end(), land.begin(), same),
                "a land list built with an empty facts store is the list built without one");
            expect(store.puts["land-entry"] == land.size() && store.puts["map-header"] >= land.size() && store.flushes == 1,
                "the cold land list stores an entry per land map and flushes once");
            const auto puts_after_cold = store.total_puts();
            const auto warm = take(skirmish::land_setup_maps(filesystem, catalog, query, 8, &store));
            expect(warm.size() == land.size() && std::equal(warm.begin(), warm.end(), land.begin(), same),
                "the stored land list is the same list, entry for entry (teams, factions, spawn capacity, unavailable)");
            expect(store.total_puts() == puts_after_cold && store.hits["land-entry"] >= land.size(),
                "the second land list is served from the store: nothing is put and every entry hits");
            const auto single = take(skirmish::land_setup_maps(filesystem, catalog, query, 1, &store));
            expect(single.size() == land.size() && std::equal(single.begin(), single.end(), land.begin(), same),
                "one worker serves the same stored land list");
            for (std::size_t index = 0; index < land.size(); ++index)
                expect(warm[index].metadata.capacity == land[index].metadata.capacity
                        && warm[index].metadata.game_types == land[index].metadata.game_types
                        && warm[index].legacy_factions == land[index].legacy_factions
                        && warm[index].embedded_preview == land[index].embedded_preview,
                    "a stored land entry keeps its lobby metadata");
            skirmish::SetupMapQuery too_many = query;
            too_many.minimum_capacity = 99;
            const auto none = take(skirmish::land_setup_maps(filesystem, catalog, too_many, 4, &store));
            expect(none.empty() && store.total_puts() == puts_after_cold, "an ineligible query is answered from the stored header facts alone");
            // A record this build cannot read is a miss: the entry is built again and the list is the same.
            store.corrupt = true;
            const auto healed = take(skirmish::land_setup_maps(filesystem, catalog, query, 4, &store));
            store.corrupt = false;
            expect(healed.size() == land.size() && std::equal(healed.begin(), healed.end(), land.begin(), same)
                    && store.puts["land-entry"] == 2 * land.size(),
                "an unreadable stored land entry is rebuilt and stored again");
            // A map file whose stamp changed (its modification time): the stored header and entry miss, both are read and stored
            // again, and the list is the same.
            {
                setup_facts_test::MemoryFacts aged;
                (void) take(skirmish::land_setup_maps(filesystem, catalog, query, 4, &aged));
                const auto entries = aged.puts["land-entry"], headers = aged.puts["map-header"];
                aged.age_stamps("map-header");
                aged.age_stamps("land-entry");
                const auto again = take(skirmish::land_setup_maps(filesystem, catalog, query, 4, &aged));
                expect(again.size() == land.size() && std::equal(again.begin(), again.end(), land.begin(), same)
                        && aged.puts["land-entry"] == 2 * entries && aged.puts["map-header"] == 2 * headers,
                    "a land map with another stamp misses its header and entry and is rebuilt, the list unchanged");
            }
            // The view's context changed (a changed XML or text record, or another catalog): the entries miss and are rebuilt, while
            // the map's own header facts, which do not depend on the catalog, still hit.
            {
                setup_facts_test::MemoryFacts changed;
                (void) take(skirmish::land_setup_maps(filesystem, catalog, query, 4, &changed));
                const auto entries = changed.puts["land-entry"], headers = changed.puts["map-header"];
                changed.context_salt = "other-view";
                const auto again = take(skirmish::land_setup_maps(filesystem, catalog, query, 4, &changed));
                expect(again.size() == land.size() && std::equal(again.begin(), again.end(), land.begin(), same)
                        && changed.puts["land-entry"] == 2 * entries && changed.puts["map-header"] == headers,
                    "a land list under another context rebuilds its entries and keeps the header facts");
            }
            // The same list through the domain entry point (the viewer's path).
            setup_facts_test::MemoryFacts both;
            const auto first = take(skirmish::setup_domain_maps(filesystem, catalog, query, true, nullptr, &both));
            const auto second = take(skirmish::setup_domain_maps(filesystem, catalog, query, true, nullptr, &both));
            expect(first.size() == on.size() && second.size() == on.size()
                    && std::equal(second.begin(), second.end(), on.begin(), [](const auto& x, const auto& y) { return x.path == y.path && x.domain == y.domain && x.name == y.name; }),
                "the space and land lists through the facts store equal the lists without it");
        }
        // The shared object-type index, data identity and start facts give the inputs the per-map read gives.
        const auto types = assets::object_type_catalog(catalog);
        const auto identity = take(skirmish::read_data_identity(filesystem));
        skirmish::CampaignStartInputsCache shared;
        shared.object_types = &types;
        const units::UnitTables none;
        std::size_t sampled = 0;
        for (std::size_t index = 0; index < land.size() && sampled < 12; index += std::max<std::size_t>(1, land.size() / 12), ++sampled) {
            skirmish::Fixture fixture; fixture.map = land[index].path;
            const auto alone = skirmish::read_land_start_inputs(fixture, filesystem, catalog, none);
            const auto cached = skirmish::read_land_start_inputs(fixture, filesystem, catalog, none, identity, shared);
            expect(static_cast<bool>(alone) == static_cast<bool>(cached), "a shared-cache read succeeds exactly when the per-map read does");
            if (!alone || !cached) continue;
            expect(alone.value().common.placements.size() == cached.value().common.placements.size()
                && alone.value().common.factions.size() == cached.value().common.factions.size()
                && alone.value().common.map_sha256 == cached.value().common.map_sha256
                && alone.value().static_tables.land_static_objects.size() == cached.value().static_tables.land_static_objects.size(),
                "a shared-cache read gives the per-map read's placements, factions and static types");
            // The setup list lends its own decode of the map: the same inputs without another one.
            const auto decoded = take(assets::load_map(filesystem, fixture.map, types));
            shared.decoded_map = &decoded;
            const auto lent = skirmish::read_start_inputs(fixture, filesystem, catalog, none, identity, shared);
            shared.decoded_map = nullptr;
            expect(static_cast<bool>(lent) && lent.value().placements.size() == alone.value().common.placements.size()
                && lent.value().map_sha256 == alone.value().common.map_sha256
                && lent.value().map_extents == alone.value().common.map_extents
                && lent.value().map_bounds.map_box == alone.value().common.map_bounds.map_box
                && lent.value().map_bounds.camera_box == alone.value().common.map_bounds.camera_box,
                "a read with a lent map gives the per-map read's inputs");
        }
    }
    expect(std::equal(space.begin(), space.end(), on.begin(), [](const auto& a, const auto& b) { return a.path == b.path; }),
        "flag on: the space maps keep their order and place");
    expect(std::all_of(land.begin(), land.end(), [](const auto& map) { return map.domain == BattleDomain::land; }),
        "land maps carry the land domain");
    skirmish::SetupMapQuery land_query;
    land_query.kind = assets::MapKind::land;
    const auto passthrough = take(skirmish::setup_domain_maps(filesystem, catalog, land_query, true));
    const auto plain = take(skirmish::setup_maps(filesystem, catalog, land_query));
    expect(passthrough.size() == plain.size(), "a non-space query is passed through unchanged");
}

// LC-85..87 on a stock map: the start's fog grid fills the terrain, the stock land types supply sensor rows, and a
// session built from it marks the spawned companies' circles in their owners' grids without fogging everything out.
std::size_t stock_sampling_structures{}; // multisampling structure types met over all stock maps (LC-89, #6183)
// LC-64..68: the stock factions' bombardment rows, from Faction and GameConstants data through the battle's damage types.
void stock_bombardment(const skirmish::LandStart& built, const skirmish::Fixture& fixture) {
    const auto& rules = built.content.land.bombardment;
    expect(rules.recharge_frames == 260U * 30U && rules.offset.z == Fixed::from_integer(600).value()
            && rules.distribution.size() == 24 && rules.players.size() == fixture.slots.size(),
        "LC-68: every stock slot has a bombardment with the 260 s recharge, 600 above, from the 24 authored sectors");
    for (const auto& slot : fixture.slots) {
        const auto* row = rules.row(slot.slot);
        const bool rebel = slot.faction == "Rebel";
        expect(row && row->salvos == (rebel ? 2U : 3U) && row->shots_per_salvo == (rebel ? 8U : 4U)
                && row->shot_frames == (rebel ? 6U : 9U) && row->salvo_frames == (rebel ? 39U : 36U)
                && row->initial_frames == (rebel ? 30U : 90U),
            "LC-66: the stock Rebel and Empire salvo counts and delays");
        expect(row && !row->shots.empty() && std::all_of(row->shots.begin(), row->shots.end(), [](const auto& shot) {
                return shot.profile.speed > Fixed{} && shot.profile.damage > Fixed{}
                    && shot.profile.damage_type != sim::tactical::no_type_index; }),
            "LC-66: the stock Rebel and Empire salvos bind with damaging projectiles whose damage type meets the armor table");
        if (row && !row->shots.empty()) std::cout << "stock bombardment " << slot.faction << " salvos=" << row->salvos
            << " shots=" << row->shots_per_salvo << " frames=" << row->initial_frames << '/' << row->shot_frames << '/'
            << row->salvo_frames << " projectiles=" << row->shots.size()
            << " damage=" << row->shots.front().profile.damage.raw() / Fixed::scale
            << " damage_type=" << row->shots.front().profile.damage_type << " blob=" << row->blob_size.raw() / Fixed::scale << '\n';
    }
}

// LC-58..63: the stock factions' bombers, from Skirmish_Land_Bomber through the bomber's flight and weapon rows to its falling
// bomb, the 120 s interval and the map's camera bounds.
void stock_bombing(const skirmish::LandStart& built, const skirmish::LandStartInputs& inputs, const skirmish::Fixture& fixture) {
    const auto& rules = built.content.land.bombing;
    expect(rules.recharge_frames == 120U * 30U && rules.players.size() == fixture.slots.size()
            && rules.box_min.x < rules.box_max.x && rules.box_min.y < rules.box_max.y,
        "LC-58/59: every stock slot has a bombing run with the 120 s interval, inside the map's camera bounds");
    const auto land_speed = [](const std::int64_t value) {
        Fixed result;
        return sim::math::try_multiply(whole(value), Fixed::from_ratio(156, 100).value(), result) ? result : Fixed{};
    };
    for (const auto& slot : fixture.slots) {
        const auto* row = rules.row(slot.slot);
        const bool rebel = slot.faction == "Rebel";
        const bool empire = slot.faction == "Empire";
        const auto bomber = rebel ? "Y-Wing_Bombing_Run" : empire ? "TIE_Bomber_Bombing_Run" : "Skipray_Bombing_Run";
        expect(row && row->bomber.type == skirmish::type_id(bomber),
            "LC-58: the stock Rebel, Empire and Underworld bombers are the Y-wing, TIE bomber and Skipray runs");
        if (!row) continue;
        const auto& unit = row->bomber;
        const auto delta = [](const Fixed a, const Fixed b) { return std::abs(a.raw() - b.raw()) <= 2; };
        expect(delta(unit.speed, land_speed(6)) && delta(unit.lift, land_speed(rebel ? 3 : 2))
                && delta(unit.turn, land_speed(rebel ? 2 : 3)) && unit.hover == whole(100) && unit.attack_range == whole(500)
                && unit.pulses == 1 && unit.pulse_frames == 6 && unit.recharge_frames == 6,
            "LC-60: the stock bomber flies at Max_Speed 6, Max_Lift and Max_Rate_Of_Turn on the land speed multiplier, "
            "Hover_Offset 100, and drops one bomb every 0.2 s within 500");
        expect(unit.shot && unit.shot->speed == whole(4) && unit.shot->damage == whole(125) && unit.shot->flight
                && unit.shot->flight->kind == sim::tactical::FlightKind::falling_bomb
                && unit.shot->damage_type != sim::tactical::no_type_index,
            "LC-69: the stock bomber's bomb is a falling BOMB whose damage type meets the armor table");
        const auto* health = built.content.durability.find(row->bomber.type);
        const auto* target = built.content.combat.find(row->bomber.type);
        const auto air = std::find_if(inputs.common.tables->categories.begin(), inputs.common.tables->categories.end(),
            [](const auto& category) { return core::iequals(category.name, "Air"); });
        std::cout << "stock bomber " << slot.faction << " " << bomber << " health_row=" << (health != nullptr)
            << " hull_raw=" << (health ? health->max_hull.raw() : 0) << " shields_raw=" << (health ? health->max_shields.raw() : 0)
            << " (50 = " << whole(50).raw() << ") combat_row=" << (target != nullptr) << " air_found="
            << (air != inputs.common.tables->categories.end()) << " air_bit=" << (air != inputs.common.tables->categories.end() ? air->value : 0)
            << " category_bits=" << (target ? target->category_bits : 0) << '\n';
        // Stock rows: the Y-wing has 50 health and 50 shield points; the TIE bomber and Skipray have 100 health and none.
        expect(health && health->max_hull == whole(rebel ? 50 : 100), "LC-58: the stock bomber reaches the battle with its health");
        expect(health && health->max_shields == whole(rebel ? 50 : 0),
            "LC-58: the stock bomber reaches the battle with its shield points (SHIELDED with Shield_Points)");
        expect(target && air != inputs.common.tables->categories.end() && (target->category_bits & air->value) != 0,
            "LC-58: the stock bomber reaches the battle as an Air object");
    }
    std::cout << "stock bombing map=" << fixture.map << " box=" << rules.box_min.x.raw() / Fixed::scale << ','
              << rules.box_min.y.raw() / Fixed::scale << '-' << rules.box_max.x.raw() / Fixed::scale << ','
              << rules.box_max.y.raw() / Fixed::scale << " preventions=" << rules.preventions.size() << '\n';
}

void stock_fog(const skirmish::LandStart& built, const skirmish::LandStartInputs& inputs, const std::uint32_t players) {
    expect(inputs.common.land_fog_cell_size == whole(15) && inputs.common.land_fog_regrow_seconds == whole(6),
        "the stock land constants are DesiredLandFOWCellSize 15 and LandFOWRegrowTime 6");
    const auto& terrain = *inputs.map.terrain;
    const auto cells = [&](const std::uint32_t samples) {
        const std::uint64_t cell = static_cast<std::uint64_t>(inputs.common.land_fog_cell_size.raw() / Fixed::scale);
        return std::min<std::uint64_t>((std::uint64_t{samples} * 20 + cell - 1) / cell, 512);
    };
    const auto& grid = built.content.fog;
    expect(grid && grid->cells_wide == cells(terrain.width) && grid->cells_tall == cells(terrain.height)
            && grid->cell_size.raw() <= whole(15).raw() && grid->map_top == whole(static_cast<std::int64_t>(terrain.height) * 20),
        "the stock land start binds a fog grid over the whole terrain");
    expect(std::any_of(built.content.sensors.begin(), built.content.sensors.end(), [](const auto& row) { return row.reveals; }),
        "stock land types supply reveal sensor rows");
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    const auto* fog = session.fog_cells();
    expect(fog != nullptr, "a stock land session has fog cells");
    if (!fog) return;
    std::size_t players_with_cells = 0;
    const auto live = session.units();
    for (std::size_t index = 0; index < built.start.setup.players.size(); ++index) {
        const auto values = fog->values(index);
        const auto revealed = static_cast<std::size_t>(std::count_if(values.begin(), values.end(), [](const auto v) { return v != 0; }));
        if (revealed > 0) ++players_with_cells;
        // A team reveals what its revealers' circles cover and nothing else. Every live object of the team with a reveal row
        // contributes at most the bounding square of its circle (range floored at 10, radius in cells = range / cell + 0.5).
        // This replaces an arbitrary "under half the map" bound: stock structures (range 300, 22 or more per team) reveal
        // far more than the companies alone, as authored.
        std::uint64_t cover = 0;
        const auto& self = built.start.setup.players[index];
        for (const auto& unit : live) {
            const auto owner = std::find_if(built.start.setup.players.begin(), built.start.setup.players.end(),
                [&](const auto& player) { return player.player_id == unit.owner; });
            const auto sensor = std::find_if(built.content.sensors.begin(), built.content.sensors.end(),
                [&](const auto& row) { return row.type_id == unit.type_id && row.reveals; });
            if (owner == built.start.setup.players.end() || owner->team_id != self.team_id || sensor == built.content.sensors.end()) continue;
            const auto range = std::max(sensor->reveal_range.raw(), whole(10).raw());
            const auto radius = static_cast<std::uint64_t>((range * 2 + grid->cell_size.raw()) / (2 * grid->cell_size.raw()));
            cover += (2 * radius + 1) * (2 * radius + 1);
        }
        std::cout << "stock land fog player=" << self.player_id << " revealed=" << revealed << " of " << values.size()
            << " cover_bound=" << cover << "\n";
        // The neutral player may see everything: Dantooine places Secondary_Abandoned_Sensor (Land_FOW_Reveal_Range 10000). The
        // bound is for the players that play.
        if (self.commandable()) expect(revealed < values.size() / 2, "a stock land player starts with less than half the map revealed");
        expect(static_cast<std::uint64_t>(revealed) <= cover, "a stock land player never reveals more than its team's reveal circles can cover");
    }
    expect(players_with_cells >= players, "every commandable stock land player starts with a revealed circle");
    // LC-86 (#6183): a placed or pre-built structure of the session that reveals shows its own cell to its owner at tick 0.
    std::size_t revealing{}, shown{};
    const auto& statics = built.content.land.static_objects;
    for (const auto& unit : built.start.setup.units) {
        if (std::find(statics.begin(), statics.end(), unit.type_id) == statics.end()) continue;
        const auto sensor = std::find_if(built.content.sensors.begin(), built.content.sensors.end(),
            [&](const auto& row) { return row.type_id == unit.type_id && row.reveals; });
        const auto owner = std::find_if(built.start.setup.players.begin(), built.start.setup.players.end(),
            [&](const auto& player) { return player.player_id == unit.owner; });
        if (sensor == built.content.sensors.end() || owner == built.start.setup.players.end()) continue;
        ++revealing;
        if (fog->revealed(static_cast<std::size_t>(owner - built.start.setup.players.begin()), unit.position)) ++shown;
    }
    std::cout << "stock land structures that reveal: " << revealing << " shown to their owner at tick 0: " << shown << "\n";
    expect(revealing > 0, "a stock land start places structures of the session that carry a REVEAL sensor row");
    expect(shown == revealing, "every revealing stock structure shows its own cell to its owner at tick 0");
    // LC-89 (#6183): a multisampling stock structure authors no hard extents, so its fog box is its model's collision box.
    std::size_t sampling{}, boxed{};
    for (const auto type : statics) {
        const auto sensor = std::find_if(built.content.sensors.begin(), built.content.sensors.end(),
            [&](const auto& row) { return row.type_id == type && row.multisample; });
        if (sensor == built.content.sensors.end()) continue;
        ++sampling;
        if (sensor->half_extents.x > Fixed{} && sensor->half_extents.y > Fixed{}) ++boxed;
    }
    std::cout << "stock land multisampling structure types: " << sampling << " with a fog box: " << boxed << "\n";
    expect(boxed == sampling, "every multisampling stock structure of the session has a non-empty fog box");
    stock_sampling_structures += sampling; // not every map places one (Alderaan places none); the maps together must
    std::cout << "stock land fog " << grid->cells_wide << 'x' << grid->cells_tall << " cell_raw=" << grid->cell_size.raw() << '\n';
}

void stock_mine_research(const EconomyRules& economy, const units::UnitTables& pad_tables) {
    // Endor carries the outpost pad. Check the actual
    // construction chain and both levels even for a faction absent from the lobby.
    const auto mine_menu = [&](const char* faction, const char* construction, const char* final_name,
        const char* selector, const char* first, const char* second, bool dual) {
        using skirmish::type_id;
        const auto source = type_id(final_name);
        const auto buyer = skirmish::faction_id(faction);
        const auto* outpost = economy.menu(type_id("Skirmish_Outpost_Pad"), buyer);
        const auto* child = economy.pads.child(type_id(construction));
        const auto* menu = economy.menu(source, buyer);
        const auto* stream = economy.earner_stream(source);
        expect(outpost && outpost->find(type_id(construction)) && child && child->constructed == source
            && menu && menu->station_producer && stream && stream->split_with_allies && stream->full_amount_to_everyone,
            "outpost construction reaches a completed mine with full allied income");
        for (const auto* name : {first, second}) {
            const auto id = type_id(name);
            const auto* card = pad_tables.find(name);
            const auto* offer = menu ? menu->find(id) : nullptr;
            const auto* profile = economy.upgrade(id);
            expect(card && offer && offer->available && offer->queue == BuildQueue::upgrades
                && offer->price == card->production.build_cost_multiplayer && offer->requirements.current_allies == 1U
                && profile && profile->income_modifiers.size() == 1
                && profile->removes_previous == (id == type_id(second) ? type_id(first) : 0),
                "each stock mine level has a buyable authored offer and exactly one land modifier");
            if (!card || !profile || profile->income_modifiers.size() != 1) continue;
            const auto& rows = card->production.income_bonuses;
            const auto authored = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
                return core::iequals(row.target_source, selector);
            });
            const auto& effect = profile->income_modifiers.front();
            expect(rows.size() == (dual ? 2U : 1U) && authored != rows.end() && authored->multiplier
                && effect.target_source == source && effect.name == core::to_lower(authored->name)
                && effect.percentage.raw() == authored->multiplier->raw() - Fixed::scale
                && effect.stacking_category == authored->stacking_category && effect.all_allies,
                "the selector resolves to the concrete land mine and preserves its authored bonus");
        }
    };
    mine_menu("Empire", "UC_Empire_Ground_Mining_Facility", "Skirmish_Ground_Mining_Facility_E",
        "Empire_Ground_Mining_Facility", "EL_Increased_Production_L1_Upgrade", "EL_Increased_Production_L2_Upgrade", false);
    mine_menu("Rebel", "UC_Rebel_Ground_Mining_Facility", "Skirmish_Ground_Mining_Facility_R",
        "Rebel_Ground_Mining_Facility", "RL_Increased_Production_L1_Upgrade", "RL_Increased_Production_L2_Upgrade", false);
    mine_menu("Underworld", "UC_Underwold_Ground_Mining_Facility", "Skirmish_Ground_Mining_Facility_U",
        "Skirmish_Ground_Mining_Facility_U", "UL_Extort_Cash_L1_Upgrade", "UL_Extort_Cash_L2_Upgrade", true);
    const auto* palace = economy.menu(skirmish::type_id("U_Ground_Palace"), skirmish::faction_id("Underworld"));
    const auto* salvage = palace ? palace->find(skirmish::type_id("UL_Bounty_Upgrade")) : nullptr;
    const auto* bounty = salvage ? economy.upgrade(salvage->type) : nullptr;
    expect(salvage && salvage->available && bounty && bounty->bounties.size() == 1,
        "WGCH-164: stock Underworld salvage sells its land payout");
    const auto trooper = skirmish::type_id("Squad_Rebel_Trooper");
    expect(std::any_of(economy.bounty_values.begin(), economy.bounty_values.end(),
            [&](const auto& row) { return row.first == trooper && row.second > Fixed{}; }),
        "a company member has a victim value, not only placed structures");
}

// LE-LOADER (installed data): the map's build pads, their menus and their prices come from the data; a pad without CAPTURE_POINT
// is an inert pad profile; the land economy rows win (LC-46); and a build on a base pad runs end to end: the pad is revealed to its
// owner (#6183), the request is accepted, the price is debited, the child grows and the constructed object replaces it.
void stock_pads(const skirmish::LandStart& built, const skirmish::LandStartInputs& inputs, const skirmish::Fixture& fixture,
    const skirmish::LandContentInputs& gates, const units::UnitTables* capture_pad) {
    const auto& economy = built.content.economy;
    const auto& pad_tables = inputs.pad_tables;
    expect(!pad_tables.units.empty() && !economy.pads.capture.empty(), "a stock land map loads its build pads and their pad rules");
    std::size_t pads{}, inert{}, menus{}, options{};
    for (const auto& pad : pad_tables.units) {
        if (!pad.build_pad) continue;
        ++pads;
        const auto* profile = economy.pads.point(skirmish::type_id(pad.id));
        // #7192: a neutral CAPTURE_POINT pad is captured once the map declares the neutral player; the stock faction pads are no
        // capture points and stay inert.
        expect(profile != nullptr && profile->build_pad && profile->captures == (pad.capture_point && economy.pads.neutral != 0),
            "a stock pad captures exactly when it is a capture point and the map declares the neutral player");
        if (profile) {
            if (!profile->captures) ++inert;
            std::vector<FactionId> expected_affiliation;
            if (pad.capture_point) {
                auto names = pad.affiliation;
                std::replace(names.begin(), names.end(), ',', ' ');
                std::istringstream tokens(names);
                std::string name;
                while (tokens >> name) for (const auto& faction : inputs.common.factions)
                    if (core::iequals(name, faction.name)) expected_affiliation.push_back(battle::faction_id(name));
                std::sort(expected_affiliation.begin(), expected_affiliation.end());
            }
            expect(profile->radius == pad.capture_radius.value_or(Fixed{}) && profile->affiliation == expected_affiliation,
                "a stock pad carries its type radius and matching capture-point affiliations");
        }
        for (const auto& group : pad.production.buildable) {
            const auto menu = std::find_if(economy.menus.begin(), economy.menus.end(), [&](const auto& row) {
                return row.station == skirmish::type_id(pad.id) && row.faction == battle::faction_id(group.faction); });
            expect(menu != economy.menus.end() && !menu->station_producer && menu->options.size() == group.types.size(),
                "a stock pad has one build menu per authored faction group with the authored entries");
            if (menu == economy.menus.end()) continue;
            ++menus;
            for (std::size_t index = 0; index < group.types.size() && index < menu->options.size(); ++index) {
                const auto* child = pad_tables.find(group.types[index]);
                const auto& option = menu->options[index];
                if (!child) continue;
                ++options;
                const auto seconds = child->production.build_time_seconds ? child->production.build_time_seconds->trunc_to_integer() : 0;
                expect(option.type == skirmish::type_id(group.types[index]) && option.kind == BuildKind::structure
                        && option.price == child->production.build_cost_multiplayer.value_or(Fixed{})
                        && option.build_frames == static_cast<std::uint32_t>(seconds) * 30,
                    "a stock build option takes its price and time from the construction child's data");
            }
        }
    }
    std::cout << "stock pads map=" << fixture.map << " pads=" << pads << " inert=" << inert << " menus=" << menus
        << " options=" << options << '\n';
    expect(pads > 0 && inert > 0 && menus > 0 && options > 0, "the stock map has inert pads with menus and priced options");
    // LE-OCCUPY (WLPA-66): a placed pad's authored hard extents and collision class become its dynamic collision body; the static
    // occupation stays empty (a pad is no terrain raster).
    {
        const auto& rows = built.content.land.pad_bodies;
        std::size_t matched{};
        for (const auto& row : rows) {
            const auto object = std::find_if(inputs.static_tables.land_static_objects.begin(), inputs.static_tables.land_static_objects.end(),
                [&](const auto& candidate) { return skirmish::type_id(candidate.id) == row.type; });
            const bool found = object != inputs.static_tables.land_static_objects.end();
            if (found && object->fog.custom_hard_x == std::optional<Fixed>(row.half_x) && object->fog.custom_hard_y == std::optional<Fixed>(row.half_y)
                && object->collision_class == std::optional<units::LandCollisionGroup>(row.group) && !object->land_obstacle) ++matched;
        }
        std::cout << "stock pad bodies map=" << fixture.map << " bodies=" << rows.size() << " matched=" << matched << '\n';
        expect(!rows.empty() && matched == rows.size(), "every stock pad body row carries its authored hard extents and collision class");
    }
    // Census of what the map places: every distinct start type with its count, whether it is a pad, and how many reached the session.
    {
        std::map<std::string, std::array<std::size_t, 3>> census; // placed, in session, pad
        for (const auto& unit : built.start.units) {
            auto& row = census[unit.type];
            ++row[0];
            row[2] = pad_tables.find(unit.type) && pad_tables.find(unit.type)->build_pad ? 1 : 0;
            if (std::any_of(built.start.setup.units.begin(), built.start.setup.units.end(),
                    [&](const auto& state) { return state.entity_id == unit.state.entity_id; })) ++row[1];
        }
        for (const auto& [type, row] : census)
            std::cout << "stock census map=" << fixture.map << " type=" << type << " placed=" << row[0] << " session=" << row[1]
                << (row[2] ? " pad" : "") << '\n';
    }
    // #7192: every capture point the session places (a neutral pad, a secondary structure, a reinforcement point) has a capturing
    // profile against the declared neutral player.
    if (economy.pads.neutral != 0) {
        std::size_t capturable{};
        for (const auto& unit : built.start.setup.units) {
            const auto row = std::find_if(inputs.static_tables.land_static_objects.begin(), inputs.static_tables.land_static_objects.end(),
                [&](const auto& candidate) { return skirmish::type_id(candidate.id) == unit.type_id && candidate.capture_point; });
            if (row == inputs.static_tables.land_static_objects.end()) continue;
            const auto* profile = economy.pads.point(unit.type_id);
            expect(profile != nullptr && profile->captures && profile->radius.raw() > 0 && profile->transition_seconds.raw() > 0
                    && !profile->affiliation.empty(),
                "a placed static capture point carries a capturing profile (radius, time, affiliation)");
            ++capturable;
        }
        std::cout << "stock capturable statics map=" << fixture.map << " count=" << capturable << '\n';
        // WBP-50 (K1203): a placed prop has no unit or object row, so the capture query must not admit it: an explicit
        // non-influencing entry exists for every placed type, or a neutral prop inside the outpost platform's 300 radius contests it.
        {
            std::size_t props{};
            for (const auto& unit : built.start.setup.units) {
                expect(economy.pads.candidate(unit.type_id) != nullptr, "every placed type has an explicit capture-candidate entry");
                const auto* entry = economy.pads.candidate(unit.type_id);
                if (entry != nullptr && !entry->collidable) ++props;
            }
            std::cout << "stock capture query map=" << fixture.map << " non-candidate objects=" << props << '\n';
        }
        // #7192 (K1203): the command post (Reinforcement_Point) and the big outpost platform (Skirmish_Outpost_Pad) must be capturable
        // by the infantry of both stock factions: one table line per placed type, and a failing expectation when a profile is off.
        {
            std::set<sim::tactical::TypeId> seen;
            for (const auto& unit : built.start.setup.units) {
                const auto* profile = economy.pads.point(unit.type_id);
                if (profile == nullptr || !seen.insert(unit.type_id).second) continue;
                const auto name = std::find_if(built.start.units.begin(), built.start.units.end(),
                    [&](const auto& placed) { return placed.state.entity_id == unit.entity_id; });
                const std::string type = name == built.start.units.end() ? std::string("?") : name->type;
                std::cout << "stock capture profile map=" << fixture.map << " type=" << type << " captures=" << profile->captures
                    << " radius=" << profile->radius.raw() / double(Fixed::scale) << " seconds=" << profile->transition_seconds.raw() / double(Fixed::scale)
                    << " affiliation=" << profile->affiliation.size() << '\n';
                if (type == "Skirmish_Outpost_Pad" || type == "Reinforcement_Point")
                    expect(profile->captures && profile->affiliation.size() >= 2 && profile->radius.raw() > 0,
                        "the command post and the outpost platform capture for both stock factions");
            }
        }
    }
    // A map that places a capture-point pad (Skirmish_Build_Pad is one) still starts; once the neutral player is declared it captures.
    if (capture_pad != nullptr) {
        auto with_capture = inputs;
        skirmish::merge_land_pad_types(with_capture.pad_tables, *capture_pad);
        const auto started = take(skirmish::build_land_start(fixture, with_capture, gates));
        const auto* profile = started.content.economy.pads.point(skirmish::type_id("Skirmish_Build_Pad"));
        expect(profile != nullptr && profile->build_pad && profile->captures == (started.content.economy.pads.neutral != 0),
            "a land start whose pads include the capture-point Skirmish_Build_Pad loads and the pad captures with a declared neutral player");
    }
    // LC-46: the land rows keep the start credits and the land cap (the builder's own rows are not used).
    for (const auto& player : economy.players)
        expect(player.credits == built.start.match.credits && player.start_tech == 1,
            "the land economy rows keep the lobby credits and the land start tech");
    expect(built.start.match.pre_built_base, "the stock pad case enables prebuilt bases");
    if (built.start.match.pre_built_base) {
        expect(!built.content.land.initial_pad_children.empty(), "prebuilt stock structure pads have a starting child");
        auto prebuilt = take(TacticalSession::create(built.start.setup, built.content));
        expect(!prebuilt.outcome(), "the stock prebuilt start has no immediate victory outcome");
        for (const auto& ledger : prebuilt.ledgers())
            expect(ledger.credits == built.start.match.credits, "prebuilt children do not debit their owners");
        bool income_child = false;
        std::size_t prebuilt_bodies = 0;
        for (const auto& [parent, child] : built.content.land.initial_pad_children) {
            const auto state = prebuilt.pads().find(parent);
            const auto unit = prebuilt.unit_state(child);
            const auto parent_unit = prebuilt.unit_state(parent);
            expect(state != prebuilt.pads().end() && state->second.constructed == child && unit,
                "a starting child is linked to its pad");
            expect(unit && parent_unit && unit->owner == parent_unit->owner,
                "a starting child belongs to its pad owner");
            if (parent_unit && std::any_of(built.content.land.pad_bodies.begin(), built.content.land.pad_bodies.end(),
                    [&](const auto& row) { return row.type == parent_unit->type_id; })) {
                ++prebuilt_bodies;
                const auto bodies = prebuilt.land_movement()->pads();
                expect(std::any_of(bodies.begin(), bodies.end(), [&](const auto& body) { return body.object == parent; }),
                    "a prebuilt pad has its collision body before the first tick");
            }
            if (unit && unit->owner == 1 && economy.stream(unit->type_id)) income_child = true;
        }
        std::cout << "prebuilt pads with bound bodies=" << prebuilt_bodies << '\n';
        expect(income_child, "a prebuilt stock child supplies an authored income stream");
        const auto initial = prebuilt.ledgers().front().credits;
        std::int64_t own_rate{};
        for (const auto& unit : built.start.setup.units) {
            const auto* stream = economy.stream(unit.type_id);
            if (unit.owner == 1 && stream && stream->automatic && stream->initially_enabled)
                own_rate += stream->per_frame.raw();
        }
        const sim::InlineExecutor income_executor;
        for (int tick = 0; tick < 30; ++tick) {
            const auto stepped = take(prebuilt.step(income_executor));
            if (tick != 0) continue;
            // LC-50 (retail 0/9 at the start): a player whose start companies are all free garrison shows population 0.
            // #7118: on a stock map both halves are asserted outright (no start company outside the garrison, population 0), and at
            // least one player must have been checked, so the assertion cannot pass without looking.
            std::size_t garrisoned_players = 0;
            for (const auto& view : stepped.snapshot->economy()) {
                const auto garrison = std::find_if(built.start.setup.free_garrisons.begin(), built.start.setup.free_garrisons.end(),
                    [&](const auto& row) { return row.player == view.player; });
                if (garrison == built.start.setup.free_garrisons.end()) continue;
                ++garrisoned_players;
                bool other_company = false;
                for (const auto& unit : built.start.setup.units) {
                    if (unit.owner != view.player) continue;
                    const bool company = std::any_of(built.content.land.companies.begin(), built.content.land.companies.end(),
                        [&](const auto& row) { return row.type == unit.type_id; });
                    if (company && !std::binary_search(garrison->registered.begin(), garrison->registered.end(), unit.entity_id))
                        other_company = true;
                }
                expect(!other_company, "LC-50: a stock start has no company outside the free garrison");
                expect(view.population == 0,
                    "LC-50: the free starting companies do not count against the stock land population (retail 0/9)");
            }
            expect(garrisoned_players > 0, "LC-50: a stock start gives at least one player a free garrison to check");
        }
        expect(prebuilt.ledgers().front().credits > initial, "the stock prebuilt source pays income");
        if (fixture.slots.size() == 2)
            expect(own_rate > 0 && prebuilt.ledgers().front().credits.raw() - initial.raw() == own_rate * 30,
                "stock income over 30 frames equals its authored per-frame stream rates");
        expect(!prebuilt.outcome(), "the idle stock prebuilt start retains an undecided victory outcome");
        auto without = fixture;
        without.match = built.start.match;
        without.match->pre_built_base = false;
        const auto off = take(skirmish::build_land_start(without, inputs, gates));
        expect(off.content.land.initial_pad_children.empty(), "prebuilt off leaves starting children absent");
        if (fixture.slots.size() == 2) {
            auto hq_fixture = fixture;
            hq_fixture.victory_condition = VictoryCondition::enemy_hq_destroyed;
            const auto hq_start = take(skirmish::build_land_start(hq_fixture, inputs, gates));
            auto setup = hq_start.start.setup;
            auto rules = hq_start.content;
            rules.fog.reset(); // Isolate the HQ victory rule from stock visibility and sensor ranges.
            std::array<sim::EntityId, 2> children{}, parents{};
            for (const auto& [parent, child] : rules.land.initial_pad_children) {
                const auto unit = std::find_if(setup.units.begin(), setup.units.end(),
                    [&](const auto& row) { return row.entity_id == child; });
                if (unit != setup.units.end() && unit->owner >= 1 && unit->owner <= 2
                    && std::binary_search(rules.victory.starbase_types.begin(), rules.victory.starbase_types.end(), unit->type_id)) {
                    children[unit->owner - 1] = child;
                    parents[unit->owner - 1] = parent;
                }
            }
            expect(children[0] != 0 && children[1] != 0, "both players have a prebuilt HQ victory child");
            if (children[0] && children[1]) {
                const auto enemy = std::find_if(setup.units.begin(), setup.units.end(),
                    [&](const auto& row) { return row.entity_id == children[1]; });
                const auto enemy_type = enemy->type_id;
                expect(std::none_of(off.start.setup.units.begin(), off.start.setup.units.end(), [&](const auto& row) {
                    return row.owner == 2 && row.type_id == enemy_type;
                }), "prebuilt off has no enemy HQ child");
                std::erase_if(setup.units, [&](const auto& row) {
                    return row.entity_id != children[0] && row.entity_id != children[1]
                        && row.entity_id != parents[0] && row.entity_id != parents[1];
                });
                setup.free_garrisons.clear(); // the isolated HQ rule keeps no start company
                std::erase_if(rules.land.initial_pad_children, [&](const auto& link) {
                    return link.second != children[0] && link.second != children[1];
                });
                std::erase_if(rules.land.occupations, [&](const auto& row) {
                    return row.object != children[0] && row.object != children[1]
                        && row.object != parents[0] && row.object != parents[1];
                });
                auto attacker = std::find_if(setup.units.begin(), setup.units.end(),
                    [&](const auto& row) { return row.entity_id == children[0]; });
                const auto target = std::find_if(setup.units.begin(), setup.units.end(),
                    [&](const auto& row) { return row.entity_id == children[1]; });
                attacker->position = target->position;
                attacker->position.x = Fixed::from_raw(target->position.x.raw() + 50 * Fixed::scale);
                rules.durability = {};
                DamageRules damage;
                damage.shield_recharge_frames = 30; damage.damage_types = 1; damage.armor_types = 1;
                damage.armor_mods = {whole(1)}; rules.durability.damage = damage;
                for (const auto type : {attacker->type_id, target->type_id}) {
                    if (std::none_of(rules.durability.profiles.begin(), rules.durability.profiles.end(),
                            [&](const auto& row) { return row.type_id == type; })) {
                        DurabilityProfile health; health.type_id = type; health.max_hull = whole(4);
                        health.allow_diminishing_firepower = false; rules.durability.profiles.push_back(health);
                    }
                }
                std::sort(rules.durability.profiles.begin(), rules.durability.profiles.end(),
                    [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
                rules.combat = {};
                CombatProfile gun;
                gun.type_id = attacker->type_id; gun.max_attack_distance = whole(150); gun.living_projectile_collision = true;
                gun.collision = CollisionBox{{whole(-2), whole(-2), whole(-2)}, {whole(2), whole(2), whole(4)}};
                WeaponProfile weapon;
                weapon.range = whole(150); weapon.min_recharge_hundredths = weapon.max_recharge_hundredths = 100;
                weapon.pulse_count = 1;
                ShotProfile shot; shot.damage = whole(4); shot.speed = whole(4); shot.max_travel = whole(500);
                weapon.shot = shot; gun.weapons.push_back(weapon); rules.combat.profiles.push_back(gun);
                if (target->type_id != attacker->type_id) {
                    auto body = gun; body.type_id = target->type_id; body.weapons.clear();
                    rules.combat.profiles.push_back(body);
                }
                std::sort(rules.combat.profiles.begin(), rules.combat.profiles.end(),
                    [](const auto& a, const auto& b) { return a.type_id < b.type_id; });
                for (const auto& profile : rules.combat.profiles)
                    rules.combat.footprints.push_back({profile.type_id, whole(2), whole(2), whole(2)});
                auto battle = take(TacticalSession::create(setup, rules));
                expect(!battle.outcome(), "the prebuilt HQ start has no immediate winner");
                expect(static_cast<bool>(battle.submit({{0, 1, 1}, {children[0]}, AttackPayload{children[1]}})),
                    "the attack on the enemy HQ is submitted");
                bool destroyed = false;
                const sim::InlineExecutor executor;
                for (int frame = 0; frame < 180 && !battle.outcome(); ++frame) {
                    const auto tick = take(battle.step(executor));
                    for (const auto& event : tick.snapshot->events())
                        destroyed |= event.kind == EventKind::unit_destroyed && event.unit == children[1];
                }
                expect(destroyed && battle.outcome() && battle.outcome()->winner == 1
                        && battle.outcome()->deciding_unit == children[1],
                    "destroying the prebuilt enemy HQ decides the HQ victory for its opponent");
            }
        }
        std::size_t retained{}, removed{};
        for (const auto& unit : built.start.units) {
            const auto* type = inputs.pad_tables.find(unit.type);
            if (!type || !type->build_pad || std::none_of(built.start.markers.begin(), built.start.markers.end(),
                    [&](const auto& marker) { return marker.record == unit.record && marker.use == battle::MarkerUse::base_position; })) continue;
            const bool exists = std::any_of(off.start.units.begin(), off.start.units.end(), [&](const auto& other) {
                return other.record == unit.record && other.state.owner == unit.state.owner && other.type == unit.type; });
            if (!type->respects_prebuilt_base) {
                expect(exists, "prebuilt off retains every opt-out marker pad");
                if (exists) ++retained;
            } else {
                expect(!exists, "prebuilt off omits each prebuilt structure marker pad");
                if (!exists) ++removed;
            }
        }
        expect(retained > 0 && removed > 0, "the stock map exercises both prebuilt marker-pad cases");
        if (fixture.slots.size() == 2 && !built.content.land.initial_pad_children.empty()) {
            const auto parent_id = built.content.land.initial_pad_children.front().first;
            const auto parent = std::find_if(built.start.units.begin(), built.start.units.end(),
                [&](const auto& unit) { return unit.state.entity_id == parent_id; });
            auto multi = inputs;
            if (parent != built.start.units.end()) {
                const auto pad = std::find_if(multi.pad_tables.units.begin(), multi.pad_tables.units.end(),
                    [&](const auto& unit) { return core::iequals(unit.id, parent->type); });
                if (pad != multi.pad_tables.units.end()) {
                    const auto group = std::find_if(pad->production.buildable.begin(), pad->production.buildable.end(),
                        [&](const auto& row) { return core::iequals(row.faction, fixture.slots[parent->state.owner - 1].faction); });
                    if (group != pad->production.buildable.end() && group->types.size() == 1) {
                        const auto second = std::find_if(multi.pad_tables.units.begin(), multi.pad_tables.units.end(),
                            [&](const auto& unit) { return unit.under_construction && !core::iequals(unit.id, group->types.front()); });
                        expect(second != multi.pad_tables.units.end(), "the stock fixture supplies a second construction type");
                        if (second != multi.pad_tables.units.end()) {
                            group->types.push_back(second->id);
                            const auto multiple = take(skirmish::build_land_start(fixture, multi, gates));
                            expect(std::none_of(multiple.content.land.initial_pad_children.begin(), multiple.content.land.initial_pad_children.end(),
                                    [&](const auto& entry) { return entry.first == parent_id; }),
                                "a multi-entry pad does not assume a starting selection");
                        }
                    } else expect(false, "the selected stock starting pad has one faction entry");
                } else expect(false, "the selected stock starting pad has a loaded type");
            } else expect(false, "the selected stock starting pad exists in the start census");
        }
    }
    // End to end: player 1 builds on one of its own pads, the available option with the shortest build time.
    const PlayerId owner = 1;
    const auto faction = battle::faction_id(fixture.slots.front().faction);
    sim::EntityId pad_entity{};
    const BuildOption* option = nullptr;
    const StationMenu* own_menu = nullptr;
    for (const auto& unit : built.start.setup.units) {
        if (unit.owner != owner) continue;
        if (std::any_of(built.content.land.initial_pad_children.begin(), built.content.land.initial_pad_children.end(),
                [&](const auto& link) { return link.first == unit.entity_id; })) continue;
        for (const auto& menu : economy.menus) {
            if (menu.station != unit.type_id || menu.faction != faction) continue;
            for (const auto& candidate : menu.options)
                if (candidate.kind == BuildKind::structure && candidate.available && candidate.price <= built.start.match.credits
                    && std::any_of(economy.pads.construction.begin(), economy.pads.construction.end(), [&](const auto& child) {
                        return child.type == candidate.type && economy.stream(child.constructed) == nullptr; })
                    && (option == nullptr || candidate.build_frames < option->build_frames)) {
                    option = &candidate; own_menu = &menu; pad_entity = unit.entity_id;
                }
        }
        if (option) break;
    }
    expect(option != nullptr, "player 1 starts with a build pad that offers an affordable structure");
    if (!option) return;
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    auto control = take(TacticalSession::create(built.start.setup, built.content));
    const sim::InlineExecutor serial;
    const auto allowed = session.pad_build_allowed(owner, pad_entity);
    expect(allowed && allowed.value(), "a stock base pad is revealed to its owner at tick 0, so a build on it is allowed");
    const auto credits = [&]() {
        for (const auto& row : session.ledgers()) if (row.player == owner) return row.credits;
        return Fixed{};
    };
    const auto price = option->price;
    const auto frames = option->build_frames;
    // A type that is not on the pad's menu for the builder's faction is refused: nothing grows, nothing is debited.
    const BuildOption* foreign = nullptr;
    for (const auto& menu : economy.menus)
        for (const auto& candidate : menu.options)
            if (foreign == nullptr && menu.faction != faction && candidate.kind == BuildKind::structure && own_menu->find(candidate.type) == nullptr)
                foreign = &candidate;
    expect(foreign != nullptr, "another faction's pad menu offers a structure that player 1's menu does not");
    if (foreign) {
        const auto refused = session.submit({{0, owner, 1}, {pad_entity}, PadBuildPayload{foreign->type}});
        expect(static_cast<bool>(refused), "the command of an unlisted structure is queued for admission");
        take(session.step(serial));
        take(control.step(serial));
        const auto idle = session.pads().find(pad_entity);
        const auto unchanged = std::find_if(control.ledgers().begin(), control.ledgers().end(),
            [&](const auto& row) { return row.player == owner; });
        expect(idle != session.pads().end() && idle->second.under_construction == 0 && idle->second.constructed == 0
                && unchanged != control.ledgers().end() && credits() == unchanged->credits,
            "a structure that is not on the pad's menu for the builder's faction is refused: nothing is built or debited");
    }
    const auto submitted = session.submit({{session.completed_tick(), owner, 2}, {pad_entity}, PadBuildPayload{option->type}});
    expect(static_cast<bool>(submitted), "the pad build request is accepted");
    if (!submitted) return;
    sim::EntityId child{};
    std::uint64_t grown_at{};
    std::optional<TacticalSession> restored_session;
    for (std::uint64_t tick = 0; tick < frames + 150; ++tick) {
        take(session.step(serial));
        take(control.step(serial));
        if (restored_session) take(restored_session->step(serial));
        const auto state = session.pads().find(pad_entity);
        if (state == session.pads().end()) break;
        if (!restored_session && state->second.under_construction != 0 && tick >= frames / 2) {
            const auto saved = take(checkpoint::save_tactical_checkpoint(session, session.pending_commands(),
                checkpoint::default_seats(session.record().setup), checkpoint::tactical_identities(built.start.setup.content_identity)));
            auto restored = take(checkpoint::load_tactical_checkpoint(saved, checkpoint::tactical_identities(built.start.setup.content_identity),
                [&](const TacticalReplay& replay) { return TacticalSession::from_replay(replay, built.content); }, serial));
            expect(restored.session.canonical_state_bytes() == session.canonical_state_bytes(),
                "a stock loaded pad restores during construction");
            restored_session.emplace(std::move(restored.session));
        }
        if (state->second.constructed != 0) { child = state->second.constructed; grown_at = tick; break; }
    }
    std::cout << "stock pad build: price=" << price.raw() / Fixed::scale << " frames=" << frames << " done at tick " << grown_at << '\n';
    const auto control_ledger = std::find_if(control.ledgers().begin(), control.ledgers().end(),
        [&](const auto& row) { return row.player == owner; });
    expect(control_ledger != control.ledgers().end() && control_ledger->credits.raw() - credits().raw() == price.raw(),
        "the price of the pad build is debited once alongside ordinary income");
    expect(child != 0 && session.unit_state(child) && session.unit_state(child)->owner == owner,
        "the constructed object replaces the construction child, owned by the builder");
    expect(grown_at + 1 >= frames && grown_at <= frames + 90, "the construction takes the authored time");
    expect(restored_session.has_value(), "the stock pad was saved while construction was pending");
    if (restored_session)
        expect(restored_session->canonical_state_bytes() == session.canonical_state_bytes(),
            "a stock pad restored mid-construction completes identically");
    std::vector<std::uint8_t> pad_baseline;
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        auto parallel = take(TacticalSession::create(built.start.setup, built.content));
        platform::ThreadWorkerAdapter executor(workers);
        expect(static_cast<bool>(parallel.submit({{0, owner, 1}, {pad_entity}, PadBuildPayload{option->type}})),
            "the stock pad digest case submits its build");
        for (int tick = 0; tick < 40; ++tick) take(parallel.step(executor));
        const auto pad = parallel.pads().find(pad_entity);
        expect(pad != parallel.pads().end() && pad->second.under_construction != 0,
            "the stock pad digest case exercises active construction");
        const auto state = parallel.canonical_state_bytes();
        if (pad_baseline.empty()) pad_baseline = state;
        else expect(state == pad_baseline, "stock pad construction agrees on 1/2/4/8 workers");
    }
}

// LC-D03/04, WLEN-36. Check the mounted tables themselves, including the unselected vehicle
// profile. Two different profiles author high ground, with no assertion about stacking.
void stock_surface_settings(const units::UnitTables& tables) {
    for (const auto* path : {"data/xml/enum/surfacefxtriggertype.xml", "data/xml/surfacefx.xml"})
        expect(std::any_of(tables.inputs.begin(), tables.inputs.end(), [&](const auto& file) {
            return file.logical_path == path && !file.source_id.empty() && !file.sha256.empty();
        }), "LC-16: installed profile inputs have mounted source records");
    const auto* troop = tables.land_surface_selector("Squad_Stormtrooper");
    const auto* infantry = tables.land_surface_profile("Infantry_Terrain_Modifier");
    const auto* vehicle = tables.land_surface_profile("Vehicle_Terrain_Modifier");
    const auto* high = tables.land_surface_profile("High_Ground");
    expect(troop && infantry && std::any_of(troop->names.begin(), troop->names.end(),
        [&](const auto& name) { return tables.land_surface_profile(name) == infantry; }),
        "LC-16: the physical squad member resolves its effective infantry profile");
    expect(infantry && infantry->trigger == 31U && vehicle && vehicle->trigger == 32U && high && high->trigger == 28U,
        "WLEN-36: installed SurfaceFX trigger enum resolves independently of material numbers");
    if (!infantry || !vehicle || !high) return;
    const auto* good = infantry->row(12).settings;
    const auto* vehicle_good = vehicle->row(12).settings;
    expect(good && good->defense_mod.value == Fixed::from_raw(Fixed::scale / 2)
        && good->damage_mod.value == whole(1)
        && (!vehicle_good || (!vehicle_good->defense_mod.value && !vehicle_good->damage_mod.value)),
        "LC-17: infantry good ground values do not leak to vehicles");
    const auto quarter = Fixed::from_raw(Fixed::scale / 4);
    for (const auto* profile : {infantry, vehicle, high}) {
        const auto* row = profile->row(13).settings;
        expect(row && row->fow_reveal_range_mod.value == quarter && row->fire_range_mod.value == quarter,
            "LC-18: installed high ground authors both ranges");
    }
    for (const auto* profile : {infantry, vehicle}) {
        for (const auto surface : {4, 14}) {
            const auto* row = profile->row(surface).settings;
            expect(row && row->speed_mod.value == Fixed::from_raw(-Fixed::scale / 2),
                "LC-19: installed water and slow ground speed");
        }
        expect(!profile->row(6).settings, "WLEN-35: mud has no verified speed consumer");
        for (const auto surface : {8, 15}) {
            const auto* row = profile->row(surface).settings;
            expect(row && row->terrain_damage.value == whole(10) && row->terrain_damage_delay_seconds.value == whole(1),
                "LC-20: installed lava and damage ground have amount and delay in seconds");
        }
    }
}

// #9314: inspect the original Team 00 marker before any tick or order. The matched
// movement comparison relocates the start and cannot detect this admission failure.
void endor_start(const vfs::Vfs& filesystem, const data::Catalog& catalog, scene::VfsAssetCache& cache,
        const std::string& name) {
    std::cout << "Endor start " << name << '\n';
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_endor.ted";
    fixture.seed = 0;
    fixture.slots = {{1, "Empire", 0, true, {}}, {2, "Rebel", 1, true, {}}};
    units::UnitTables empty;
    const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty));
    fixture.map_sha256 = discovered.common.map_sha256;
    fixture.match = discovered.common.match_defaults;
    fixture.match->pre_built_base = true;
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    std::set<std::string> requested{name};
    for (const auto& side : discovered.factions)
        if (side.faction == "Empire" || side.faction == "Rebel") requested.insert(side.forces.begin(), side.forces.end());
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    for (auto& side : inputs.factions) {
        if (side.faction == "Empire") side.forces = {name};
        if (side.faction == "Rebel") side.forces.clear();
    }
    const auto built = take(skirmish::build_land_start(fixture, inputs, take(skirmish::authored_land_content_inputs(tables))));
    stock_mine_research(built.content.economy, inputs.pad_tables);
    if (name == "Imperial_Stormtrooper_Squad") {
        stock_surface_settings(tables);
        // Use the outpost's existing construction chains, with synthetic radii and no prebuilt children.
        using skirmish::type_id;
        const char* plain = "Skirmish_Ground_Mining_Facility_E";
        const char* producer = "Skirmish_Ground_Mining_Facility_R";
        const char* powered = "Skirmish_Ground_Mining_Facility_U";
        const char* site = "UC_Empire_Ground_Mining_Facility";
        const std::vector<data::ValueOverride> edits{
            {plain, "Tactical_Buildable_Objects_Multiplayer", {","}},
            {plain, "Behavior", {"IDLE"}}, {plain, "LandBehavior", {"IDLE"}},
            {plain, "Reinforcement_Prevention_Radius", {"91.5f", "TBD"}},
            {producer, "Behavior", {"IDLE"}}, {producer, "LandBehavior", {"IDLE"}},
            {producer, "Reinforcement_Prevention_Radius", {"72"}},
            {powered, "Reinforcement_Prevention_Radius", {"80"}},
            {powered, "Behavior", {"IDLE, energy_pool"}},
            {site, "Reinforcement_Prevention_Radius", {"123"}}};
        const auto overlay = take(data::with_overrides(catalog, edits));
        auto off = fixture;
        off.match->pre_built_base = false;
        auto loaded = take(skirmish::read_land_start_inputs(off, filesystem, overlay, tables));
        const auto* tower = loaded.pad_tables.find(plain);
        expect(tower && tower->production.buildable.empty() && !tower->production.reinforcement_prevention_radius
            && loaded.pad_prevention_radii.contains(type_id(plain)) && loaded.pad_prevention_radii.contains(type_id(producer))
            && loaded.pad_tables.find(powered) && !loaded.pad_prevention_radii.contains(type_id(powered))
            && !loaded.pad_prevention_radii.contains(type_id(site)),
            "LC-45: the normal loader separates menu-less bodies, energy pools and construction sites");
        loaded.factions = inputs.factions;
        const auto mod = take(skirmish::build_land_start(off, loaded, take(skirmish::authored_land_content_inputs(tables))));
        const auto& rules = mod.content.land.reinforcement;
        const auto* first = rules.prevention(type_id(plain));
        const auto* second = rules.prevention(type_id(producer));
        expect(first && first->radius == Fixed::from_ratio(183, 2).value() && !first->needs_power
            && second && second->radius == whole(72) && !second->needs_power
            && !rules.prevention(type_id(powered)) && !rules.prevention(type_id(site)),
            "LC-45: loaded construction offers supply only the two ordinary completed radii");
    }
    const auto& start = built.start;
    // SK-11 takes the last matching TED record first.
    const auto& placements = inputs.common.placements;
    const auto marker = std::find_if(placements.rbegin(), placements.rend(), [](const auto& row) {
        return row.marker && core::iequals(row.type, "Team_00_Spawn_Point_Marker");
    });
    const auto entry = std::find_if(start.units.begin(), start.units.end(), [](const auto& unit) {
        return unit.role == battle::UnitRole::free_unit && unit.state.owner == 1;
    });
    if (marker == placements.rend() || !marker->position || entry == start.units.end())
        throw std::runtime_error("missing Endor spawn marker or starting company for " + name);
    const auto& origin = *marker->position;
    const auto real = [](Fixed n) { return static_cast<double>(n.raw()) / Fixed::scale; };
    // The original-marker probe recorded these coordinates to two decimal places.
    expect(std::abs(real(origin.x) - 1293.65) < 0.01 && std::abs(real(origin.y) - 3137.27) < 0.01,
        "Endor exercises the reported Team 00 start");
    expect(entry->type == name && entry->record == marker->record && entry->state.position == origin,
        "Endor declares the requested company at the first Team 00 spawn in creation order");
    expect(std::any_of(start.setup.units.begin(), start.setup.units.end(), [&](const auto& unit) {
        return unit.entity_id == entry->state.entity_id && unit.owner == 1
            && unit.type_id == entry->state.type_id && unit.position == origin;
    }), "the declared Endor company reaches the session setup at its marker");
    const auto binding = std::find_if(built.content.land.companies.begin(), built.content.land.companies.end(),
        [&](const auto& row) { return row.type == entry->state.type_id; });
    if (binding == built.content.land.companies.end()) throw std::runtime_error("missing Endor binding for " + name);
    const auto& company = binding->company;
    const auto plan = units::plan_land_company(company);
    if (!plan || plan->members.empty()) throw std::runtime_error("empty Endor roster for " + name);

    auto session = take(TacticalSession::create(start.setup, built.content));
    const auto* movement = session.land_movement();
    if (!movement) throw std::runtime_error("missing Endor movement for " + name);
    const auto squads = movement->squads();
    const auto members = movement->members();
    std::cout << "Endor " << name << " roots=" << squads.size() << " members=" << members.size() << '\n';
    const auto roots = plan->forms_squads ? plan->squads.size() : plan->members.size();
    expect(squads.size() == roots && members.size() == plan->members.size(),
        "Endor admits the full starting company before the first move");
    if (squads.size() != roots || members.size() != plan->members.size()) return;
    expect(squads.front().object == entry->state.entity_id, "the first live squad retains the declared identity");
    // Both surviving K1202 controls were displaced. The corrected plane admits their first body at the marker.
    if (name == "Imperial_Armor_Group" || name == "Imperial_Light_Scout_Squad")
        expect(squads.front().position.x == origin.x && squads.front().position.y == origin.y,
            "Endor admits the lead tank or bike at the authored start");
    std::size_t next = 0;
    for (std::size_t i = 0; i < squads.size(); ++i) {
        const auto& squad = squads[i];
        std::cout << "  squad " << i << " at " << real(squad.position.x) << ',' << real(squad.position.y) << '\n';
        const auto root = session.unit_state(squad.object);
        expect(root && root->owner == 1 && root->type_id == binding->type && squad.maximum_speed > Fixed{}
            && root->position.x == squad.position.x && root->position.y == squad.position.y,
            "each Endor squad is a live mobile Empire company root at its movement position");
        const auto count = plan->forms_squads ? plan->squads[i].members.size() : 1U;
        bool anchored = false;
        for (std::size_t k = 0; k < count; ++k, ++next) {
            const auto& member = members[next];
            const auto unit = session.unit_state(member.object);
            expect(member.squad == i && member.source == company.members[next]
                && (next == 0 || members[next - 1].object < member.object),
                "Endor members retain authored creation and squad order");
            expect(unit && unit->owner == 1 && unit->type_id == binding->members[next].type
                && unit->position.x == member.position.x && unit->position.y == member.position.y,
                "each Endor physical member is live at its movement position");
            anchored |= member.position == squad.position;
        }
        expect(anchored, "each Endor squad starts on one of its physical members");
    }
}

// LC-43/79/80: isolate whole-company admission with installed movement masks, geometry and member order.
void stock_company_fit(units::LoadInput load) {
    load.types = {"Rebel_Artillery_Brigade", "Imperial_Light_Scout_Squad", "Lancet_Air_Wing",
        "Empire_MDU_Company", "Rebel_MDU_Company", "Underworld_MDU_Company", "MZ8_Pulse_Cannon_Tank_Company",
        "Rebel_Speeder_Wing", "Rebel_Infantry_Squad", "Imperial_Stormtrooper_Squad"};
    const auto tables = take(units::load_unit_tables(load));
    auto bindings = take(skirmish::build_land_bindings(tables, load.types, adapter_inputs(tables)));
    const auto& artillery = bindings.land.companies.front();
    const auto& bodies = artillery.members;
    using skirmish::type_id;
    testing::require(bodies.size() == 4 && !artillery.company.members.front().create_team
        && bodies[0].type == type_id("MPTL") && bodies[1].type == bodies[0].type
        && bodies[2].type == type_id("MPTL_Spotter") && bodies[3].type == bodies[2].type,
        "the mounted artillery company has two launchers followed by two spotters in a linear layout");
    const auto margin = [&](std::size_t i) {
        const auto& a = bodies[i - 1];
        const auto& b = bodies[i];
        return a.hard_y.raw() + b.hard_y.raw() + land_formation_spacing_scale / 2
            * (a.formation_spacing.value().raw() + b.formation_spacing.value().raw())
            - a.locomotion.radius.raw() - b.locomotion.radius.raw();
    };
    expect(margin(1) < 0 && margin(2) < 0 && margin(3) > 0,
        "the mounted radii exceed the first two slot steps only");

    LandTerrainInput field;
    field.width = field.height = 128; field.spacing = whole(20);
    field.heights.resize(128 * 128); field.surfaces.resize(128 * 128);
    field.passability.assign(128 * 128, bindings.land.clear_bit);
    field.movement_masks = std::move(bindings.movement_masks);
    TacticalContent content;
    content.domain = BattleDomain::land;
    content.land_terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(field))));
    content.land = std::move(bindings.land);
    auto& rules = content.land.reinforcement;
    rules.enabled = true; rules.use_points = false; rules.base_capacity = 50; rules.caps = {{1, 50}, {2, 50}};
    content.economy.players = {{1, whole(1000), 0}, {2, whole(1000), 0}};
    content.economy.players.back().reinforcement_yaw = whole(45);
    TacticalSetup setup;
    setup.domain = BattleDomain::land; setup.seed = 17; setup.content_identity[0] = 7;
    setup.players = {{1, 1, 1, player_flag_commandable}, {2, 2, 2, player_flag_commandable}};
    auto session = take(TacticalSession::create(setup, content));
    for (const auto& company : content.land.companies) {
        const sim::math::Vec3 site{whole(1200), whole(1200), {}};
        for (const auto player : {1U, 2U})
            if (!take(session.reinforcement_point(player, company.type, site)))
                throw std::runtime_error("clear-ground drop refused for " + company.company.id + " player " + std::to_string(player));
    }
}

// The Remake's land skirmish maps (its own custom ones; the stock names hold one-player placeholders): each must be listed with
// at least two players, usable, and must start for a human on each side as the viewer starts it.
int remake_land_maps(const std::filesystem::path& game, const std::filesystem::path& mod) {
    auto roots = vfs::mod_chain_roots(mod);
    for (const auto& [name, root] : roots) if (!std::filesystem::is_directory(root)) {
        std::cout << "SKIPPED: Remake chain layer is not installed: " << name << '\n';
        return 77;
    }
    roots.emplace_back("expansion", game / "corruption" / "Data");
    roots.emplace_back("base", game / "GameData" / "Data");
    auto chain = take(vfs::resolve_manifest_chain(roots));
    std::vector<vfs::MountSpec> specs;
    for (auto& layer : chain) specs.push_back(std::move(layer.mount));
    const auto filesystem = take(vfs::Vfs::mount(specs));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::remake));
    scene::VfsAssetCache cache(filesystem);
    skirmish::SetupMapQuery query;
    query.custom.reset();
    const auto maps = take(skirmish::land_setup_maps(filesystem, loaded.catalog, query));
    std::size_t started{};
    for (const auto& map : maps) {
        std::cout << "remake land map " << map.path << " | " << map.name << " | players=" << map.metadata.capacity.value_or(0)
            << " custom=" << map.metadata.custom.value_or(false) << " teams=" << map.teams.size() << " | "
            << (map.unavailable.empty() ? "usable" : map.unavailable) << std::endl;
        for (const bool vehicles : {false, true}) {
            const auto refused = [&](const std::string& step, const core::Diagnostic& why) {
                std::cout << "remake land start " << map.path << " vehicles=" << vehicles << " refused at " << step << ": "
                    << core::format_diagnostic(why) << std::endl;
            };
            skirmish::Fixture fixture;
            fixture.map = map.path;
            fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
            const units::UnitTables empty;
            auto discovered = skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, empty);
            if (!discovered) { refused("the map read", discovered.error()); continue; }
            fixture.map_sha256 = discovered.value().common.map_sha256;
            skirmish::set_land_vehicles_only(discovered.value(), vehicles);
            units::LoadInput load;
            load.domain = BattleDomain::land; load.catalog = &loaded.catalog; load.filesystem = &filesystem;
            load.model = cache.access().model;
            const auto tables = skirmish::load_land_start_tables(discovered.value(), load);
            if (!tables) { refused("the unit load", tables.error()); continue; }
            std::cout << "remake land companies vehicles=" << vehicles << " count=" << tables.value().land_companies.size() << std::endl;
            auto inputs = skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, tables.value());
            if (!inputs) { refused("the start read", inputs.error()); continue; }
            skirmish::set_land_vehicles_only(inputs.value(), vehicles);
            const auto content = skirmish::authored_land_content_inputs(tables.value());
            if (!content) { refused("the content", content.error()); continue; }
            const auto built = skirmish::build_land_start(fixture, inputs.value(), content.value());
            if (!built) { refused("the start", built.error()); continue; }
            auto session = TacticalSession::create(built.value().start.setup, built.value().content);
            if (!session) { refused("the session", session.error()); continue; }
            std::cout << "remake land start " << map.path << " vehicles=" << vehicles << " starts, units="
                << built.value().start.units.size() << std::endl;
            if (!vehicles) ++started; // the vehicles-only start is reported above, not required
        }
    }
    expect(maps.size() >= 5, "the Remake's five two-or-more-player land maps are listed");
    expect(std::all_of(maps.begin(), maps.end(), [](const auto& map) {
        return map.unavailable.empty() && map.metadata.capacity.value_or(0) >= 2; }), "each listed Remake land map is usable");
    // #13249: Rebel and Empire author empty starting lists here, so the plain start has no company at all.
    expect(started == maps.size(), "each listed Remake land map starts with the companies the mod authors, also with none");
    return checks.finish();
}

void stock_vehicle_start(const vfs::Vfs& filesystem, const data::Catalog& catalog, scene::VfsAssetCache& cache) {
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_naboo.ted";
    fixture.slots = {{1, "Empire", 0, true, {}}, {2, "Rebel", 1, true, {}}};
    units::UnitTables empty;
    auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty));
    fixture.map_sha256 = discovered.common.map_sha256;
    skirmish::set_land_vehicles_only(discovered, true);
    // Match the viewer's two loads, including the default forces and the selected companies' members.
    std::set<std::string> requested;
    for (const auto& side : discovered.factions) {
        if (side.faction != "Empire" && side.faction != "Rebel") continue;
        requested.insert(side.forces.begin(), side.forces.end());
        requested.insert(side.vehicle_forces.begin(), side.vehicle_forces.end());
    }
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    skirmish::set_land_vehicles_only(inputs, true);
    const auto built = take(skirmish::build_land_start(fixture, inputs, take(skirmish::authored_land_content_inputs(tables))));
    for (const auto& slot : fixture.slots) {
        std::vector<std::string> actual;
        for (const auto& unit : built.start.units)
            if (unit.role == battle::UnitRole::free_unit && unit.state.owner == slot.slot) actual.push_back(unit.type);
        const auto expected = slot.faction == "Empire"
            ? std::vector<std::string>{"Imperial_Armor_Group", "Imperial_Anti_Infantry_Brigade"}
            : std::vector<std::string>{"Rebel_Light_Tank_Brigade", "Rebel_Heavy_Tank_Brigade"};
        expect(actual == expected,
            "each human receives both stock vehicle companies in order and no default infantry");
    }
    // Exercise the viewer's two mounted loads without a renderer. Refuse an empty console list
    // even if the ordinary start happened to create all the expected free companies.
    bool offered = false;
    for (const auto& binding : built.content.land.companies) {
        const auto eligible = land_console_company(built.content.land, binding, built.content.economy);
        if (binding.company.id == "Imperial_Armor_Group" || binding.company.id == "Imperial_Anti_Infantry_Brigade"
            || binding.company.id == "Rebel_Heavy_Tank_Brigade")
            expect(eligible && !binding.company.production.prerequisites.empty(),
                "a bound stock vehicle company keeps its purchase prerequisite and is offered by the console");
        if (!eligible) continue;
        if (std::none_of(built.start.units.begin(), built.start.units.end(), [&](const auto& unit) {
            return unit.role == battle::UnitRole::free_unit && unit.state.type_id == binding.type;
        })) continue;
        if (!std::all_of(binding.company.members.begin(), binding.company.members.end(), [&](const auto& member) {
            const auto* body = tables.find(member.type);
            return body && !body->model_path.empty() && skirmish::type_id(body->id) == skirmish::type_id(member.type)
                && !(body->kind == units::UnitKind::squadron && !body->members.empty());
        })) continue;
        std::cout << "Land spawn candidate " << binding.company.id << " members=" << binding.members.size() << '\n';
        if (binding.company.id == "Rebel_Light_Tank_Brigade" && binding.members.size() == 5
            && binding.company.population_value == 1U && std::all_of(binding.members.begin(), binding.members.end(),
                [](const auto& member) { return member.type == skirmish::type_id("T2B_Tank"); }))
            offered = true;
    }
    expect(offered, "the mounted stock roster offers the full five-tank Rebel light brigade for one population");
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    const auto* movement = session.land_movement();
    if (!movement) throw std::runtime_error("missing stock vehicle movement");
    const auto squads = movement->squads();
    for (const auto& unit : built.start.units) {
        if (unit.role != battle::UnitRole::free_unit) continue;
        const auto root = session.unit_state(unit.state.entity_id);
        expect(root && root->owner == unit.state.owner && root->type_id == unit.state.type_id
            && std::any_of(squads.begin(), squads.end(), [&](const auto& squad) {
                return squad.object == unit.state.entity_id && !squad.has_formation && squad.maximum_speed > Fixed{};
            }), "each free vehicle company creates an independent mobile root");
    }
    stock_company_fit(load);
}

// The lobby's read-ahead over the stock land maps: what the process adds at its peak, what stays when it is done, and the
// time per map. It reads as the viewer does (one resolver, the same bytes of kept models); the entries are the list's.
void setup_read_memory(const vfs::Vfs& mounted, const data::Catalog& loaded) {
    namespace lp = eawr::core::load_profile;
    const std::shared_ptr<const vfs::Vfs> filesystem(std::shared_ptr<void>{}, &mounted);
    const std::shared_ptr<const data::Catalog> catalog(std::shared_ptr<void>{}, &loaded);
    const auto mib = [](const std::uint64_t bytes) { return static_cast<double>(bytes) / 1048576.0; };
    const auto listed = take(skirmish::land_setup_map_headers(mounted, loaded, {}, 1, nullptr));
    std::vector<skirmish::SetupMap> kept_entries, plain_entries;
    for (const std::uint64_t budget : {64ULL << 20, 0ULL}) {
        const auto before = core::host::process_memory_bytes().private_bytes;
        std::atomic<std::uint64_t> peak{before};
        std::atomic<bool> stop{};
        std::thread sampler([&] {
            while (!stop.load()) {
                peak = std::max(peak.load(), core::host::process_memory_bytes().private_bytes);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        lp::Recording recording;
        lp::active = &recording;
        auto& entries = budget ? kept_entries : plain_entries;
        const auto begun = core::host::monotonic_ns();
        {
            const auto resolver = skirmish::land_setup_resolver(filesystem, catalog, nullptr, budget);
            for (auto map : listed) {
                const auto start = core::host::monotonic_ns();
                resolver->resolve(map);
                std::cout << "land setup read: " << map.path << " ms=" << (core::host::monotonic_ns() - start) / 1000000
                          << " private_mib=" << mib(core::host::process_memory_bytes().private_bytes) << '\n';
                entries.push_back(std::move(map));
            }
        }
        const auto total_ms = (core::host::monotonic_ns() - begun) / 1000000;
        lp::active = nullptr;
        stop = true;
        sampler.join();
        const auto after = core::host::process_memory_bytes().private_bytes;
        const auto cost = [&](const lp::Phase phase) { return recording.costs[static_cast<std::size_t>(phase)].inclusive_ms; };
        std::cout << "land setup read-ahead: kept_model_mib=" << mib(budget) << " maps=" << entries.size() << " ms=" << total_ms
                  << " base_mib=" << mib(before) << " peak_added_mib=" << mib(peak.load() - before)
                  << " held_mib=" << (after > before ? mib(after - before) : 0.0) << " map_ms=" << cost(lp::Phase::map)
                  << " model_ms=" << cost(lp::Phase::model) << " unit_tables_ms=" << cost(lp::Phase::unit_tables)
                  << " resolve_ms=" << cost(lp::Phase::catalog_resolve) << std::endl;
        if (budget && before) // 0: the host cannot say
            expect(peak.load() - before <= 200ULL << 20, "reading the land maps ahead adds at most 200 MiB");
    }
    expect(kept_entries.size() == listed.size() && std::equal(kept_entries.begin(), kept_entries.end(), plain_entries.begin(),
        [](const skirmish::SetupMap& a, const skirmish::SetupMap& b) {
            return a.path == b.path && !a.pending && !b.pending && a.unavailable == b.unavailable && a.teams.size() == b.teams.size();
        }), "keeping models between maps changes no entry");
}

// WLPA-01, LP-03: exercise the installed walker's mask and size class together on raw map values.
void stock_walker_passability(const skirmish::LandStartBindings& bindings) {
    const auto& company = bindings.land.companies.at(0);
    const auto& profile = company.members.at(0).locomotion;
    LandTerrainInput input;
    input.width = 5;
    input.height = 3;
    input.spacing = profile.radius; // the soft radius reaches both neighbouring rows
    input.heights.resize(15);
    input.surfaces.resize(15);
    // One row across a shielded Rebel wall ends at water. Impassable cells flank the row.
    input.passability = {256, 256, 256, 256, 256,
                           1,   1, 8 | 64, 1, 32,
                         256, 256, 256, 256, 256};
    input.movement_masks = bindings.movement_masks;
    const auto terrain = std::make_shared<const LandTerrain>(take(LandTerrain::build(std::move(input))));
    const auto grid = take(LandOccupancy::create(terrain, bindings.land.clear_bit));
    LandPathRequest request;
    request.entity = 1;
    request.mask = terrain->movement_mask(company.company.members.at(0).movement_class).value();
    request.occupation_width = profile.occupation_width;
    request.radius = profile.radius;
    const auto centre = [&](std::uint32_t cell) { return land_cell_centre(cell, terrain->spacing()); };
    request.start = {centre(1), centre(1)};
    request.end = {centre(3), centre(1)};
    LandPathArena arena;
    expect(request.mask == (1U | 8U | 64U) && request.occupation_width == 1,
        "the stock large walker uses its wall mask on a one-cell terrain grid");
    expect(LandPathBackend::plan(grid, arena, request).status == LandPathStatus::found
        && land_segment_admitted(grid, request.start, request.end, request.radius, request.mask, request.occupation_width),
        "the walker can cross the wall even when its soft footprint overlaps forbidden ground");
    request.end.x = centre(4);
    expect(LandPathBackend::plan(grid, arena, request).status == LandPathStatus::destination_blocked
        && !land_segment_admitted(grid, request.start, request.end, request.radius, request.mask, request.occupation_width),
        "both search and movement refuse the water cell itself");
}

int installed(const std::filesystem::path& fixtures, std::string_view scenario = {}) {
    const auto root = testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || root->empty()) { std::cout << "SKIPPED: no game data\n"; return 77; }
    if (scenario == "--remake-maps") {
        const auto mod = testing::environment("EAWR_REMAKE_MOD_CHAIN");
        if (!mod || mod->empty()) { std::cout << "SKIPPED: no Remake mod chain\n"; return 77; }
        return remake_land_maps(*root, *mod);
    }
    std::vector<vfs::MountSpec> mounts;
    for (const auto* folder : {"corruption", "GameData"})
        mounts.push_back(take(vfs::resolve_manifest_mount(folder, std::filesystem::path(*root) / folder / "Data")).mount);
    const auto filesystem = take(vfs::Vfs::mount(mounts));
    const auto loaded = take(data::load_catalog(filesystem, data::Profile::foc));
    scene::VfsAssetCache cache(filesystem); const auto access = cache.access();
    if (scenario == "--vehicles-only") {
        stock_vehicle_start(filesystem, loaded.catalog, cache);
        return checks.finish();
    }
    if (scenario == "--setup-memory") {
        setup_read_memory(filesystem, loaded.catalog);
        return checks.finish();
    }
    if (scenario == "--endor") {
        for (const auto* name : {"Imperial_Stormtrooper_Squad", "Imperial_Heavy_Scout_Squad", "Imperial_Armor_Group",
                "Imperial_Heavy_Assault_Company", "Darth_Team", "Imperial_Light_Scout_Squad"})
            endor_start(filesystem, loaded.catalog, cache, name);
        return checks.finish();
    }
    const auto maps = take(skirmish::land_setup_maps(filesystem, loaded.catalog));
    live_stock_move(filesystem, loaded.catalog, cache);
    reinforcement_points(filesystem, loaded.catalog, cache, maps);
    units::LoadInput all_load; all_load.domain = BattleDomain::land; all_load.catalog = &loaded.catalog;
    all_load.filesystem = &filesystem; all_load.model = access.model;
    for (const auto& definition : loaded.catalog.definitions()) {
        const auto kind = core::to_lower(definition.type_name);
        if (definition.namespace_winner && definition.category == data::Category::game_object && kind.ends_with("company"))
            all_load.types.push_back(definition.id);
    }
    const auto all_tables = take(units::load_unit_tables(all_load));
    const auto* walker = all_tables.find("Destroyer_Droid");
    const auto automatic = walker ? units::load_land_fire_deployment(all_load, *walker) : std::nullopt;
    expect(automatic && automatic->automatic && automatic->clocks
        && automatic->shield_only_deployed && !automatic->shield_mesh.empty()
        && automatic->walk_distance > Fixed{} && automatic->walk_speed > Fixed{}
        && !automatic->body.mobile && automatic->body.deployed,
        "LDA-01: an automatic holder without a DEPLOY button binds both clips, shield and short gait");
    const auto all_gates = adapter_inputs(all_tables);
    const std::array<std::string, 1> assault{"Imperial_Heavy_Assault_Company"};
    stock_walker_passability(take(skirmish::build_land_bindings(all_tables, assault, all_gates)));
    std::size_t admitted{}, refused{};
    for (const auto& name : all_load.types) {
        const std::array<std::string, 1> selected{name};
        const auto binding = skirmish::build_land_bindings(all_tables, selected, all_gates);
        if (binding) ++admitted;
        else { ++refused; std::cout << "land binding refusal: " << binding.error().message << '\n'; }
    }
    expect(admitted > 0 && admitted + refused == all_load.types.size(), "every stock land company has a binding or a named refusal");
    std::cout << "stock land bindings valid=" << admitted << " refused=" << refused << '\n';
    for (const auto* name : {"Bothan_Civ_Company_Mission", "Empire_Prison_Survivors_01", "Empire_Prison_Survivors_02",
        "Geonosian_Resistors", "Bothan_Resistors"}) {
        const std::array<std::string, 1> selected{name};
        const auto binding = skirmish::build_land_bindings(all_tables, selected, all_gates);
        expect(binding && !binding.value().land.companies.front().effective_team_max_speed,
            "LC-83 stock generic-team company is admitted without a container speed cap");
        if (binding) std::cout << "stock generic-team admitted: " << name << '\n';
    }
    // LE-LOADER: the stock capture-point pad, merged into one map's pad rules to prove a map that places it still starts.
    units::LoadInput capture_load; capture_load.domain = BattleDomain::land; capture_load.catalog = &loaded.catalog;
    capture_load.filesystem = &filesystem; capture_load.model = access.model; capture_load.types = {"Skirmish_Build_Pad"};
    const auto capture_pad = take(units::load_unit_tables(capture_load));
    for (const std::uint32_t players : {2U, 8U}) {
        const auto map_name = players == 2 ? "_mp_land_alderaan" : "_mp_land_dantooine";
        const auto selected = std::find_if(maps.begin(), maps.end(), [&](const auto& map) {
            return map.path.find(map_name) != std::string::npos && map.unavailable.empty() && map.metadata.capacity == players && map.teams.size() >= 2
                && map.teams[0].spawn_capacity.value_or(0) >= players / 2 && map.teams[1].spawn_capacity.value_or(0) >= players / 2;
        });
        expect(selected != maps.end(), "stock land map exists for requested 1v1/4v4 capacity");
        if (selected == maps.end()) continue;
        skirmish::Fixture fixture; fixture.map = selected->path; fixture.seed = 91;
        for (std::uint32_t slot = 1; slot <= players; ++slot) {
            const auto team = slot <= players / 2 ? 0U : 1U;
            fixture.slots.push_back({slot, team == 0 ? "Rebel" : "Empire", team, true, {}});
        }
        units::UnitTables empty;
        const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, empty));
        fixture.map_sha256 = discovered.common.map_sha256;
        fixture.match = discovered.common.match_defaults;
        fixture.match->pre_built_base = true;
        units::LoadInput load; load.domain = BattleDomain::land; load.catalog = &loaded.catalog;
        load.filesystem = &filesystem; load.model = access.model;
        for (const auto& faction : discovered.factions) for (const auto& type : faction.forces)
            if (std::find(load.types.begin(), load.types.end(), type) == load.types.end()) load.types.push_back(type);
        auto tables = take(units::load_unit_tables(load));
        tables.land_static_objects = discovered.static_tables.land_static_objects;
        tables.unresolved.insert(tables.unresolved.end(), discovered.static_tables.unresolved.begin(), discovered.static_tables.unresolved.end());
        const auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, loaded.catalog, tables));
        auto gates = adapter_inputs(tables);
        std::size_t bound_static{}, gated_static{}, census_static{}, refused_static{};
        std::size_t bound_authored_offsets{}, bound_test_offsets{}, scale_only_refused{};
        for (const auto& object : tables.land_static_objects) {
            if (!object.land_obstacle) { ++census_static; std::cout << "static census-only: " << object.id << '\n'; continue; }
            skirmish::LandStaticGate gate; gate.type = object.id;
            // Raw enum binding remains explicit; geometry/refinement use sourced defaults.
            const auto obstacle = std::find_if(gates.unverified_passability_bits.begin(), gates.unverified_passability_bits.end(),
                [](const auto& row) { return row.name == "Obstacle"; });
            if (obstacle != gates.unverified_passability_bits.end()) gate.primary_passability = obstacle->bits;
            const auto binding = skirmish::build_land_static_binding(tables, object, gate, gates.unverified_passability_bits);
            if (binding) {
                ++bound_static; gates.unverified_static_objects.push_back(gate);
                if (object.x_offset && object.y_offset) ++bound_authored_offsets;
                else ++bound_test_offsets;
                std::cout << "static bound with raw-bit gate: " << object.id << " offsets="
                    << (object.x_offset && object.y_offset ? "authored" : "model-fallback") << '\n';
            }
            else {
                if (!object.scale_factor && binding.error().message.find("unverified-static-scale") != std::string::npos) {
                    auto witness = gate; witness.scale_factor = whole(1);
                    if (skirmish::build_land_static_binding(tables, object, witness, gates.unverified_passability_bits)) {
                        ++scale_only_refused;
                        std::cout << "static refused-only-absent-scale: " << object.id << '\n';
                    }
                }
                if (binding.error().message.find("gate") != std::string::npos
                    && object.width && object.height) ++gated_static;
                else ++refused_static;
                std::cout << "static named refusal/gate: " << binding.error().code << ' ' << binding.error().message << '\n';
            }
        }
        expect(bound_static + gated_static + census_static + refused_static == tables.land_static_objects.size(), "every stock scene type has a named audit result");
        std::cout << "stock static map=" << fixture.map << " bound=" << bound_static << " gated=" << gated_static
            << " census-only=" << census_static << " refused=" << refused_static
            << " bound-authored-offsets=" << bound_authored_offsets << " bound-model-fallback-offsets=" << bound_test_offsets
            << " scale-only-refused=" << scale_only_refused << " raw-passability-bits=engine\n";
        const auto authored = take(skirmish::build_land_start(fixture, inputs, gates));
        const auto& terrain = *authored.content.land_terrain;
        expect(terrain.movement_mask("Hover") == (1U | 32U | 64U), "stock Hover admits water");
        expect(terrain.movement_mask("LargeWalker") == (1U | 8U | 64U), "stock LargeWalker admits Rebel walls");
        expect(terrain.movement_mask("LargeHover") == (1U | 16U | 32U | 64U), "stock LargeHover admits Empire walls and water");
        expect(terrain.movement_mask("Infantry") == (1U | 64U | 128U), "stock Infantry admits infantry-only ground");
        // #6144 census: the map objects the start removes (an owner that is a playable faction, or no player). The viewer's land
        // static composition draws none of them; a stock map that authors some is the real case.
        std::cout << "stock removed map=" << fixture.map << " players=" << players << " removed=" << authored.start.removed.size() << '\n';
        for (const auto& removed : authored.start.removed)
            std::cout << "stock removed record=" << removed.record << " type=" << removed.type << " faction=" << removed.faction
                << " reason=" << to_string(removed.reason) << '\n';
        stock_fog(authored, inputs, players);
        stock_bombardment(authored, fixture);
        stock_bombing(authored, inputs, fixture);
        stock_pads(authored, inputs, fixture, gates, players == 2 ? &capture_pad : nullptr);
        {
            // The live land path carries the option in the match, not in Fixture::pre_built_base: with it off, the completed
            // children's static rows (HQ relevance among them) must not load, while the prebuilt-on read has them.
            auto off_fixture = fixture;
            off_fixture.match->pre_built_base = false;
            const auto off_inputs = take(skirmish::read_land_start_inputs(off_fixture, filesystem, loaded.catalog, tables));
            const auto has_row = [](const skirmish::LandStartInputs& read, sim::tactical::TypeId type) {
                return std::any_of(read.static_tables.land_static_objects.begin(), read.static_tables.land_static_objects.end(),
                    [&](const auto& row) { return skirmish::type_id(row.id) == type; });
            };
            std::size_t children_with_rows{};
            for (const auto& [parent, child] : authored.content.land.initial_pad_children) {
                (void)parent;
                const auto unit = std::find_if(authored.start.units.begin(), authored.start.units.end(),
                    [&](const auto& row) { return row.state.entity_id == child; });
                if (unit == authored.start.units.end()) continue;
                if (has_row(inputs, unit->state.type_id) && !has_row(off_inputs, unit->state.type_id)) ++children_with_rows;
                expect(!has_row(off_inputs, unit->state.type_id), "prebuilt off loads no static row for a completed pad child");
            }
            expect(authored.content.land.initial_pad_children.empty() || children_with_rows > 0,
                "prebuilt on loads the completed children's static rows that prebuilt off omits");
        }
        if (players == 2) {
            authored_open_ground_rear(authored);
            for (const auto* name : {"Bothan_Civ_Company_Mission", "Geonosian_Resistors"})
                stock_generic_team_moves(authored, all_tables, all_gates, name);
        }
        else compare_turning(authored, false);
        std::vector<std::string> selected_types;
        for (const auto& company : tables.land_companies) selected_types.push_back(company.id);
        // The authored overload also binds the map's pad types: bind the same merged tables on the explicit path.
        auto bound_tables = tables;
        skirmish::merge_land_pad_types(bound_tables, inputs.pad_tables);
        skirmish::merge_land_pad_types(bound_tables, inputs.bomber_tables);
        skirmish::merge_land_strike_types(bound_tables, inputs.strike_projectiles);
        // #6992: the land viewer merges the same pad types into its tables and draws every admitted station unit, so each is
        // pickable when it has a row with a mouse-sensitive flag (a pad's TACTICAL_BUILD_OBJECTS or a structure's SELECTABLE); the model count is
        // reported. A selectable pre-built structure is the other half (the factory a click should select).
        {
            std::map<sim::tactical::PlayerId, std::pair<std::size_t, std::size_t>> pickable; // owner -> pads, selectable structures
            std::size_t unpickable{}, unmodelled{};
            std::vector<std::string> unpickable_rows;
            for (const auto& unit : authored.start.units) {
                if (unit.role != battle::UnitRole::station) continue;
                const auto in_setup = std::any_of(authored.start.setup.units.begin(), authored.start.setup.units.end(),
                    [&](const auto& state) { return state.entity_id == unit.state.entity_id; });
                if (!in_setup) continue;
                const auto* row = bound_tables.find(unit.type);
                if (row == nullptr || !row->mouse_sensitive) {
                    ++unpickable;
                    unpickable_rows.push_back(unit.type + (row == nullptr ? " (no row)" : " (not mouse sensitive)") + " owner=" + std::to_string(unit.state.owner));
                    continue;
                }
                if (row->model_path.empty()) ++unmodelled;
                if (row->build_pad) ++pickable[unit.state.owner].first;
                else if (row->selectable) ++pickable[unit.state.owner].second;
            }
            std::size_t pads{}, structures{};
            for (const auto& [owner, counts] : pickable) {
                (void)owner;
                pads += counts.first;
                structures += counts.second;
            }
            std::cout << "stock pickable map=" << fixture.map << " players=" << players << " owners=" << pickable.size()
                << " pads=" << pads << " structures=" << structures << " unpickable=" << unpickable << " unmodelled=" << unmodelled << '\n';
            for (const auto& row : unpickable_rows) std::cout << "stock unpickable " << row << '\n';
            expect(pickable.size() >= 2 && pads > 0, "each team base (the markers are per team, not per player) owns pickable pads");
            expect(authored.content.land.initial_pad_children.empty() || structures > 0,
                "a pre-built start has a selectable structure (the factory) to click");
        }
        // #6993: the authored overload also binds the companies the structures' menus sell, after the selected ones.
        const auto offered_types = skirmish::land_offered_companies(inputs, selected_types);
        auto explicit_gates = gates;
        skirmish::add_offered_collision_classes(explicit_gates, inputs, offered_types);
        auto bindings = take(skirmish::build_land_bindings(bound_tables, selected_types, explicit_gates, offered_types));
        skirmish::bind_land_bombardment(fixture, inputs, bound_tables, bindings);
        skirmish::bind_land_bombing(fixture, inputs, bound_tables, bindings);
        expect(authored.start.setup.content_identity == take(skirmish::build_land_start(fixture, inputs, bindings)).start.setup.content_identity,
            "stock L3 authored overload equals the explicit binding path");
        if (players == 2) {
            skirmish::LandDeployedSellers sellers;
            const auto mounted = take(skirmish::build_land_start(fixture, inputs, gates, load, sellers));
            const auto& builders = mounted.content.land.builders;
            const auto& fire = mounted.content.land.fire_deployments;
            const auto check_fire = [&](const char* name, bool mobile_body, std::size_t mounts) {
                const auto type = skirmish::type_id(name);
                const auto found = fire.find(type);
                const auto* combat = mounted.content.combat.find(type);
                expect(found != fire.end() && !builders.contains(type) && combat
                    && std::any_of(combat->weapons.begin(), combat->weapons.end(),
                        [](const auto& weapon) { return weapon.hardpoint == object_weapon; }),
                    "LC-31: each independent artillery holder has its own body weapon and deployment policy");
                if (found == fire.end()) return;
                const auto& policy = found->second;
                expect(policy.clocks && policy.clocks->deploy.held_ticks && policy.clocks->undeploy.held_ticks
                    && policy.body.mobile == mobile_body && policy.body.deployed != mobile_body
                    && policy.mounts.size() == mounts
                    && std::all_of(policy.mounts.begin(), policy.mounts.end(), [&](const auto& gate) {
                        return gate.mobile != mobile_body && gate.deployed == mobile_body;
                    }), "LC-31: mounted clips and complementary XML hardpoint permissions survive binding");
            };
            check_fire("MPTL", false, 0);
            check_fire("MAL_Rocket_Vehicle", false, 0);
            check_fire("SPMAT_Walker", false, 4);
            check_fire("Dark_Trooper_PhaseIII", true, 6);
            const auto spotter = skirmish::type_id("MPTL_Spotter");
            expect(!fire.contains(spotter) && !builders.contains(spotter),
                "LC-31: the nondeploying spotter does not inherit the company switch");
            expect(authored.content.land.builders.empty()
                && mounted.start.setup.content_identity != authored.start.setup.content_identity,
                "WLAB-17: mounted deployment data participates in the land start identity");
            for (const auto* faction : {"Rebel", "Empire", "Underworld"}) {
                const auto type = skirmish::type_id(std::string(faction) + "_Mobile_Defense_Unit");
                const auto* abilities = mounted.content.abilities.find(type);
                expect(sellers.contains(type) && builders.contains(type) && !fire.contains(type) && abilities && ability_slot(*abilities, AbilityKind::deploy)
                    && builders.at(type).attachment == sellers.at(type).attachment
                    && builders.at(type).deploy.held_ticks == sellers.at(type).deploy.held_ticks
                    && builders.at(type).undeploy.almost_finished_ticks == sellers.at(type).undeploy.almost_finished_ticks,
                    "WLAB-17: the offered mobile company binds both clocks, its switch and held socket");
                const auto& stores = mounted.content.land.builder_sellers;
                const auto& economy = mounted.content.economy;
                expect(stores.contains(type) && stores.at(type).offers.size() == 3
                    && stores.at(type).blocking_radius == whole(10) && stores.at(type).visible_when_empty == true
                    && stores.at(type).child_persists == false && !economy.pads.point(type),
                    "WBP-06: all three choices are bound on each mobile member outside fixed pad rules");
                if (!stores.contains(type) || !sellers.contains(type)) continue;
                const auto& store = stores.at(type);
                for (const auto& source : sellers.at(type).offers) {
                    const auto* choice = store.find(skirmish::faction_id(faction), source.unfinished);
                    const auto* menu = economy.menu(type, source.faction);
                    const auto* option = menu ? menu->find(source.unfinished) : nullptr;
                    const auto* product = economy.pads.child(source.unfinished);
                    expect(choice && choice->product.constructed == source.replacement && choice->product.price == source.credits
                        && source.seconds && choice->product.seconds == source.seconds->trunc_to_integer() && !choice->product.child_persists
                        && choice->sale && choice->sale->type == source.replacement && choice->requirements == source.requirements
                        && mounted.content.durability.find(source.unfinished) && mounted.content.durability.find(source.replacement)
                        && product && product->constructed == source.replacement && option && option->available
                        && option->kind == sim::tactical::BuildKind::structure && option->price == source.credits
                        && option->disabled_reason.empty() && !menu->station_producer,
                        "WBP-10/18: each product has lifecycle data and is listed as a pad card, never an ordinary buy");
                }
            }
        }
        // #9426: the stock factions' beacon (Multiplayer_Beacon_Type, Beacon_Lifetime_In_Secs) reaches the land start for every seat, with
        // the lifetime in logical frames from the beacon object's own tag.
        {
            const auto& rules = authored.start.setup.beacon_rules;
            expect(rules.size() == players, "#9426: every stock land seat gets a beacon rule");
            for (const auto& rule : rules) {
                const auto object = std::find_if(loaded.catalog.definitions().begin(), loaded.catalog.definitions().end(), [&](const auto& value) {
                    return value.category == data::Category::game_object && skirmish::type_id(value.id) == rule.type; });
                bool lifetime_from_data = false;
                if (object != loaded.catalog.definitions().end()) {
                    const auto resolved = loaded.catalog.resolve(object->id, data::Category::game_object);
                    const auto* tag = resolved ? resolved.value().value("Beacon_Lifetime_In_Secs") : nullptr;
                    lifetime_from_data = tag && std::llround(std::stod(std::string(tag->value.raw_text))
                        * static_cast<double>(sim::tactical::logical_frames_per_second)) == static_cast<long long>(rule.lifetime_frames);
                }
                expect(lifetime_from_data, "#9426: a stock land beacon rule resolves to a real beacon object whose lifetime tag gives the frames");
            }
            expect(std::is_sorted(rules.begin(), rules.end(), [](const auto& a, const auto& b) { return a.player < b.player; }),
                "#9426: land beacon rules are ascending by issuer");
        }
        if (players == 2) {
            const std::vector<data::ValueOverride> overrides{{"Rebel", "Land_Skirmish_AI_Default_Forces", {}}};
            const auto omitted = take(data::with_overrides(loaded.catalog, overrides));
            const auto missing = take(skirmish::read_land_start_inputs(fixture, filesystem, omitted, tables));
            const auto empty_start = take(skirmish::build_land_start(fixture, missing, bindings));
            expect(std::any_of(empty_start.notes.begin(), empty_start.notes.end(), [](const auto& note) { return note.find("Faction Rebel") != std::string::npos; }),
                "missing mounted faction forces tag produces an explicit start note");
        }
        compare(fixture, inputs, bindings);
        std::cout << "installed land start players=" << players << " map=" << fixture.map << " authored locomotion; engine terrain bits and explicit collision-order test gates\n";
    }
    naboo_turning_move(filesystem, loaded.catalog, cache);
    domain_lists(filesystem, loaded.catalog, fixtures);
    setup_to_land_start(filesystem, loaded.catalog, cache, maps);
    expect(stock_sampling_structures > 0, "the stock maps place multisampling structures, so the fog box check above is not vacuous");
    return checks.finish();
}

void live_stock_move(const vfs::Vfs& filesystem, const data::Catalog& catalog, scene::VfsAssetCache& cache) {
    // Reproduce the L6 stock capture without a renderer or its input scheduler.
    skirmish::Fixture fixture;
    fixture.map = "data/art/maps/_mp_land_naboo.ted";
    fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, true, {}}};
    units::UnitTables empty;
    const auto discovered = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, empty));
    fixture.map_sha256 = discovered.common.map_sha256;
    units::LoadInput load;
    load.domain = BattleDomain::land; load.catalog = &catalog; load.filesystem = &filesystem;
    load.model = cache.access().model;
    std::set<std::string> requested;
    for (const auto& slot : fixture.slots) {
        const auto faction = std::find_if(discovered.factions.begin(), discovered.factions.end(),
            [&](const auto& row) { return row.faction == slot.faction; });
        if (faction != discovered.factions.end()) requested.insert(faction->forces.begin(), faction->forces.end());
    }
    load.types.assign(requested.begin(), requested.end());
    auto tables = take(units::load_unit_tables(load));
    for (const auto& company : tables.land_companies)
        for (const auto& member : company.members) requested.insert(member.type);
    load.types.assign(requested.begin(), requested.end());
    tables = take(units::load_unit_tables(load));
    const auto inputs = take(skirmish::read_land_start_inputs(fixture, filesystem, catalog, tables));
    auto gates = adapter_inputs(tables);
    gates.last_known_capacity = {{1, 50}, {2, 50}};
    const auto built = take(skirmish::build_land_start(fixture, inputs, gates));
    auto session = take(TacticalSession::create(built.start.setup, built.content));
    const auto before = session.land_movement()->checkpoint();
    const auto instances = session.snapshot()->instances();
    const LandMovingMember* selected_member = nullptr;
    for (const auto& member : before.members) {
        const auto owned = std::find_if(instances.begin(), instances.end(), [&](const auto& row) {
            return row.entity_id == member.object && row.owner == 1;
        });
        if (owned == instances.end()) continue;
        if (!selected_member || member.position.y < selected_member->position.y
            || (member.position.y == selected_member->position.y && member.object < selected_member->object))
            selected_member = &member;
    }
    if (!selected_member) throw std::runtime_error("stock live witness needs an authored Rebel member");
    const auto& parent = before.squads[selected_member->squad];
    const auto root = parent.object;
    // Restore the original turning witness now covered by the #4840 correction.
    Fixed destination_x;
    if (!sim::math::try_add(parent.position.x, whole(100), destination_x))
        throw std::runtime_error("stock live turning destination overflow");
    const auto destination = sim::math::Vec3{destination_x, parent.position.y, {}};
    const auto submitted = session.submit({{11, 1, 0}, {root}, MovePayload{destination}});
    if (!submitted) throw std::runtime_error(submitted.error().message);
    const auto stopped = session.submit({{111, 1, 1}, {root}, StopPayload{}});
    if (!stopped) throw std::runtime_error(stopped.error().message);
    const auto real = [](Fixed value) { return static_cast<double>(value.raw()) / Fixed::scale; };
    const auto trace = [&] {
        const auto* motion = session.land_movement();
        const auto squads = motion->squads();
        const auto found = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == root; });
        if (found == squads.end()) throw std::runtime_error("stock live reproduction lost its squad");
        const auto index = static_cast<std::size_t>(found - squads.begin());
        std::cout << "L6 headless tick=" << session.completed_tick() << " root=" << root
            << " position=" << real(found->position.x) << ',' << real(found->position.y)
            << " speed=" << real(found->speed) << " max=" << real(found->maximum_speed)
            << " order=" << static_cast<unsigned>(found->order) << " path=" << static_cast<unsigned>(found->path.status)
            << " nodes=" << found->path.nodes.size() << " next=" << found->next_node
            << " contacts=" << motion->contacts().size() << '\n';
        for (const auto& member : motion->members()) if (member.squad == index) {
            std::cout << "L6 member=" << member.object << " position=" << real(member.position.x) << ',' << real(member.position.y)
                << " state=" << static_cast<unsigned>(member.state) << " speed=" << real(member.speed)
                << " max=" << real(member.profile.maximum_speed) << " accel=" << real(member.profile.acceleration)
                << " walk=" << member.profile.walk_transition << " start_gate=" << member.gates.start_almost_finished
                << " animation_gate=" << member.gates.animation_prevents_movement << " mask=" << member.mask
                << " assigned=" << real(member.assigned_speed) << " collision=" << real(member.collision_speed)
                << " terrain_blocked=" << member.terrain_blocked << " lock=" << member.collision_lock << '\n';
        }
    };
    trace();
    const sim::InlineExecutor executor;
    for (int tick = 0; tick < 151; ++tick) {
        const auto result = take(session.step(executor));
        for (const auto& diagnostic : result.diagnostics) std::cout << "L6 diagnostic " << diagnostic.message << '\n';
        if (tick == 11 || tick == 49 || tick == 109 || tick == 149) trace();
    }
    bool moved = false;
    const auto squads = session.land_movement()->squads();
    const auto selected = std::find_if(squads.begin(), squads.end(), [&](const auto& row) { return row.object == root; });
    const auto index = static_cast<std::size_t>(selected - squads.begin());
    for (const auto& member : session.land_movement()->members()) if (member.squad == index) {
        const auto initial = std::find_if(before.members.begin(), before.members.end(),
            [&](const auto& row) { return row.object == member.object; });
        const double displacement_x = real(member.position.x) - real(initial->position.x);
        const double displacement_y = real(member.position.y) - real(initial->position.y);
        moved |= displacement_x * displacement_x + displacement_y * displacement_y > 100.0;
    }
    expect(moved, "stock Naboo authored squad moves after the same L6 move/stop command stream");

    // #5204 (WLPA-84/85/86): one stock squad ordered 400 units from its stock spawn reaches the target. The baseline prints the
    // stock radius, hard extents, gap and slot spread of the squad so the layout figures are on record.
    {
        struct MoveRun { std::int64_t arrived{-1}; std::uint64_t ticks{}; LandMovement::Checkpoint state; };
        // One move of the stock squad on the given executor. Diagnostics print the parent, its members and the retained
        // contacts at fixed ticks, so a stalled move shows which gate holds it.
        const auto move_run = [&](const sim::PartitionExecutor& workers, int limit, bool diagnostics) {
            auto long_session = take(TacticalSession::create(built.start.setup, built.content));
            const auto start = long_session.land_movement()->checkpoint();
            const auto& start_squad = start.squads[selected_member->squad];
            Fixed far_x;
            if (!sim::math::try_add(start_squad.position.x, whole(400), far_x)) throw std::runtime_error("stock 400-unit destination overflow");
            const auto far_submitted = long_session.submit({{11, 1, 0}, {root}, MovePayload{sim::math::Vec3{far_x, start_squad.position.y, {}}}});
            if (!far_submitted) throw std::runtime_error(far_submitted.error().message);
            if (diagnostics) {
                Fixed widest, deepest;
                for (const auto& member : start.members) if (member.squad == selected_member->squad) {
                    std::cout << "L6 rows member=" << member.object << " radius=" << real(member.profile.radius) << " hard=" << real(member.hard_x)
                        << ',' << real(member.hard_y) << " gap=" << real(member.gap) << " slot=" << real(member.slot.x) << ',' << real(member.slot.y) << '\n';
                    widest = std::max(widest, Fixed::from_raw(member.slot.y.raw() < 0 ? -member.slot.y.raw() : member.slot.y.raw()));
                    deepest = std::max(deepest, Fixed::from_raw(-member.slot.x.raw()));
                }
                std::cout << "L6 rows squad=" << root << " rear=" << real(start_squad.rear_extent) << " half_width=" << real(widest)
                    << " depth=" << real(deepest) << " mapped=" << start_squad.has_mapped << '\n';
            }
            MoveRun run;
            for (int tick = 0; tick < limit && run.arrived < 0; ++tick) {
                take(long_session.step(workers));
                run.ticks = static_cast<std::uint64_t>(tick) + 1;
                if (long_session.land_movement()->squads()[selected_member->squad].order == sim::tactical::LandMoveOrder::reached) run.arrived = tick;
                if (diagnostics && (tick == 0 || tick == 1 || tick == 4 || tick == 29 || tick == 99 || tick == 299 || tick == 999 || tick == 2399)) {
                    const auto& movement = *long_session.land_movement();
                    const auto& parent_now = movement.squads()[selected_member->squad];
                    std::cout << "L6 diag tick=" << tick << " order=" << static_cast<int>(parent_now.order) << " speed=" << real(parent_now.speed)
                        << " facing=" << real(parent_now.facing) << " turning=" << parent_now.turning << " node=" << parent_now.next_node << '/'
                        << parent_now.path.nodes.size() << " pos=" << real(parent_now.position.x) << ',' << real(parent_now.position.y)
                        << " rear=" << real(parent_now.rear_extent) << " mapped_axis=" << real(parent_now.mapped_axis)
                        << " contacts=" << movement.contacts().size() << '\n';
                    for (const auto& row : movement.members()) if (row.squad == selected_member->squad)
                        std::cout << "L6 diag   member=" << row.object << " pos=" << real(row.position.x) << ',' << real(row.position.y)
                            << " slot=" << real(row.slot.x) << ',' << real(row.slot.y) << " speed=" << real(row.speed) << " state="
                            << static_cast<int>(row.state) << " collision_speed=" << real(row.collision_speed)
                            << " terrain_blocked=" << row.terrain_blocked << '\n';
                    for (const auto& c : movement.contacts()) std::cout << "L6 diag   contact " << c.first << '-' << c.second
                        << " kind=" << static_cast<int>(c.kind) << " state=" << static_cast<int>(c.state)
                        << " target=" << real(c.terrain_target.x) << ',' << real(c.terrain_target.y) << " search=" << static_cast<int>(c.search)
                        << " route=" << static_cast<int>(c.route) << " installed=" << c.installed << '\n';
                }
            }
            run.state = long_session.land_movement()->checkpoint();
            const auto& end_squad = run.state.squads[selected_member->squad];
            if (diagnostics) std::cout << "L6 400-unit move arrived_tick=" << run.arrived << " position=" << real(end_squad.position.x) << ','
                << real(end_squad.position.y) << " from=" << real(start_squad.position.x) << ',' << real(start_squad.position.y) << '\n';
            return run;
        };
        const sim::InlineExecutor serial_executor;
        const auto arrived = move_run(serial_executor, 2400, true);
        expect(arrived.arrived >= 0, "#5204 a stock squad ordered 400 units from its stock spawn reaches the target");
        // Worker matrix: the same move at 1/2/4/8 workers and with reversed partitions ends in the identical state.
        constexpr int matrix_ticks = 600;
        const auto reference = move_run(serial_executor, matrix_ticks, false);
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            platform::ThreadWorkerAdapter threads(workers);
            expect(move_run(threads, matrix_ticks, false).state == reference.state, "#5204 stock move equals at 1/2/4/8 workers");
        }
        test_support::ReverseOrderExecutor reversed(4);
        expect(move_run(reversed, matrix_ticks, false).state == reference.state, "#5204 stock move equals with reverse partitions");
    }
}

}
int main(int argc, char** argv) {
    try {
        if (argc == 2 && (std::string_view(argv[1]) == "--endor" || std::string_view(argv[1]) == "--vehicles-only"
                || std::string_view(argv[1]) == "--setup-memory" || std::string_view(argv[1]) == "--remake-maps"))
            return installed({}, argv[1]);
        if (argc >= 2 && std::string_view(argv[1]) == "--installed") return installed(argc >= 3 ? std::filesystem::path(argv[2]) : std::filesystem::path());
        contracts(); lazy_land_list_contract(); return checks.finish();
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
