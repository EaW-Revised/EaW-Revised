#include "calibration_result.hpp"
#include "scenario_internal.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/core/json_text.hpp"
#include "eawr/core/build_identity.hpp"
#include "eawr/core/text.hpp"
#include "eawr/vfs/vfs.hpp"
#include "eawr/campaign/shared_unit_tables.hpp"
#include "eawr/platform/live_ai.hpp"
#include "eawr/platform/live_scripts.hpp"
#include <numeric>

#include <charconv>
#include <iostream>
#include <stdexcept>

namespace sim_headless::calibration {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace dg = eawr::data::galactic;
namespace sk = eawr::skirmish;
namespace math = eawr::sim::math;
namespace tac = eawr::sim::tactical;
namespace units = eawr::units;
using eawr::sim::math::Fixed;
using eawr::core::json_quote;
using eawr::sim::EntityId;

template<class T> T checked(eawr::core::Result<T> result) {
    if (!result) throw std::runtime_error(eawr::core::format_diagnostic(result.error()));
    return std::move(result).value();
}

inline std::uint64_t number(std::string_view text) {
    std::uint64_t value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::runtime_error("expected unsigned integer");
    return value;
}

struct Entry {
    const units::UnitType* type;
    std::int64_t cost;
    bool hero;
};

struct Fight {
    std::uint64_t seed{};
    std::vector<Entry> roster;
    std::vector<Slot> slots;
};

using Pool = std::map<std::string, Entry>;

inline Fight request(const std::string& line, const Pool& pool) {
    const auto doc = JsonReader(line).document();
    if (!doc || !doc->array() || doc->items.size() != 3 || !doc->items.front().digits())
        throw std::runtime_error("expected [seed, left roster, right roster]");
    Fight fight;
    fight.seed = number(*doc->items.front().digits());
    bool station = false;
    for (unsigned side : {1U, 2U}) {
        const auto* names = doc->items[side].array();
        if (!names || names->empty() || names->size() > 32) throw std::runtime_error("invalid fleet size");
        for (const auto& name : *names) {
            if (!name.text() || !pool.contains(*name.text())) throw std::runtime_error("unknown roster type");
            const auto entry = pool.at(*name.text());
            if (entry.type->kind == units::UnitKind::station) {
                if (station || side != 2) throw std::runtime_error("only one defending station allowed");
                station = true;
            }
            fight.roster.push_back(entry);
            fight.slots.push_back({side, entry.cost, true});
        }
    }
    return fight;
}

inline void report(const Result& result, std::uint64_t ticks, std::string_view hash,
                   const tac::TacticalSession* world = nullptr, const Contact* contact = nullptr) {
    std::vector<std::uint8_t> orders;
    if (world) for (const auto& command : world->executed_commands()) {
        const auto body = checked(tac::encode_command_body(command, world->initial_setup()));
        orders.insert(orders.end(), body.begin(), body.end());
    }
    std::cout << "{\"winner\":" << result.winner << ",\"lost\":[" << result.lost[0] << ',' << result.lost[1]
              << "],\"order_count\":" << (world ? world->executed_commands().size() : 0) << ",\"orders\":" << json_quote(eawr::sim::sha256_hex(orders))
              << ",\"ticks\":" << ticks << ",\"state\":" << json_quote(hash) << ",\"survivors\":[";
    for (std::size_t side = 0; side < 2; ++side) {
        std::cout << (side ? ",[" : "[");
        bool comma = false;
        for (auto index : result.survivors[side]) {
            if (comma) std::cout << ',';
            std::cout << index;
            comma = true;
        }
        std::cout << ']';
    }
    std::cout << ']';
    if (contact) std::cout << contact->fields();
    std::cout << '}' << std::endl;
}

inline Fixed whole(std::int64_t n) { return Fixed::from_raw(n * Fixed::scale); }

struct Arena {
    std::string planet;
    sk::StartInputs map;
    std::array<eawr::battle::MapPlacement, 2> starts;
};

// Match ordinary campaign entry: the first complete defender marker and its
// nearest complete attacker marker. Equal distances keep map record order.
inline Arena arena(const dg::GalacticData& data, const eawr::vfs::Vfs& files,
                   const eawr::data::Catalog& catalog, const units::UnitTables& tables) {
    const auto identity = checked(sk::read_data_identity(files));
    sk::CampaignStartInputsCache cache;
    for (const auto& planet : data.planets) {
        if (!planet.galactic_position || !planet.has_planetary_behavior() || data.galaxy_art_object(planet.name)
            || planet.space_tactical_map.empty()) continue;
        sk::Fixture fixture;
        fixture.map = planet.space_tactical_map;
        if (!eawr::core::to_lower(fixture.map).starts_with("data/art/maps/")) fixture.map = "Data/Art/Maps/" + fixture.map;
        const auto path = eawr::vfs::canonicalize(fixture.map);
        if (!path) continue;
        fixture.map = path.value();
        auto inputs = sk::read_start_inputs(fixture, files, catalog, tables, identity, cache);
        if (!inputs || !inputs.value().map_extents) continue;
        const auto& placements = inputs.value().placements;
        const auto defender = std::find_if(placements.begin(), placements.end(), [](const auto& p) {
            return p.marker && p.position && p.orientation_degrees && eawr::core::iequals(p.type, "Defending Forces Position");
        });
        if (defender == placements.end()) continue;
        const eawr::battle::MapPlacement* attacker = nullptr;
        Fixed nearest{};
        for (const auto& p : placements) {
            if (!p.marker || !p.position || !p.orientation_degrees || !eawr::core::iequals(p.type, "Attacker Entry Position")) continue;
            math::Vec3 d;
            if (!math::try_subtract(p.position->x, defender->position->x, d.x)
                || !math::try_subtract(p.position->y, defender->position->y, d.y)
                || !math::try_subtract(p.position->z, defender->position->z, d.z)) continue;
            const auto distance = math::length(d);
            if (distance && (!attacker || distance.value() < nearest)) {
                attacker = &p;
                nearest = distance.value();
            }
        }
        if (!attacker || nearest == Fixed{}) continue;
        const std::array starts{*attacker, *defender};
        return {planet.name, std::move(inputs).value(), starts};
    }
    throw std::runtime_error("no campaign space map with bounds and opposing fleet entry markers");
}

inline void battle(Fight fight, const units::UnitTables& tables, const sk::SessionContent& content,
                   const std::array<std::uint8_t, 32>& identity, const std::array<std::string, 2>& factions,
                   const Arena& field, const eawr::vfs::Vfs& files,
                   const eawr::sim::PartitionExecutor& executor, std::uint64_t limit) {
    sk::SkirmishStart start;
    start.map = field.map.map;
    start.map_sha256 = field.map.map_sha256;
    start.victory_condition = tac::VictoryCondition::none;
    auto& setup = start.setup;
    setup.seed = fight.seed;
    setup.content_identity = identity;
    for (tac::PlayerId side : {1U, 2U}) {
        eawr::battle::StartPlayer player;
        player.faction = factions[side - 1];
        player.lobby = true;
        player.human = false;
        player.player = {side, side, eawr::battle::faction_id(player.faction), tac::player_flag_commandable};
        setup.players.push_back(player.player);
        start.players.push_back(player);
    }
    // Allocate entities and formation positions in canonical order. Keep the
    // reverse mapping so reported survivors still index the submitted rosters.
    std::vector<EntityId> ids(fight.roster.size());
    std::vector<std::size_t> order(ids.size());
    std::iota(order.begin(), order.end(), std::size_t{});
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) {
        if (fight.slots[a].side != fight.slots[b].side) return fight.slots[a].side < fight.slots[b].side;
        return fight.roster[a].type->id < fight.roster[b].type->id;
    });
    std::map<EntityId, std::string> labels;
    std::array<std::int64_t, 2> count{};
    for (const auto& slot : fight.slots) ++count[slot.side - 1];
    std::array<std::int64_t, 2> placed{};
    for (const auto i : order) {
        const auto& type = *fight.roster[i].type;
        tac::UnitState state;
        state.entity_id = static_cast<EntityId>(setup.units.size() + 1);
        state.type_id = eawr::battle::type_id(type.id);
        state.owner = fight.slots[i].side;
        const auto side = state.owner - 1;
        const auto z = type.movement.layer_z_adjust.value_or(Fixed{});
        const auto& marker = field.starts[side];
        const auto yaw = marker.orientation_degrees->z;
        const auto turns = checked(math::divide(yaw, whole(360)));
        const auto offset = whole((2 * placed[side]++ + 1 - count[side]) * 150);
        state.position = checked(eawr::battle::layer_position(*marker.position, z));
        state.position.x = checked(math::subtract(state.position.x, checked(math::multiply(offset, math::sin_turn(turns)))));
        state.position.y = checked(math::add(state.position.y, checked(math::multiply(offset, math::cos_turn(turns)))));
        state.rotation = checked(scenario_detail::staged_rotation(yaw, Fixed::from_raw(-z.raw())));
        ids[i] = state.entity_id;
        setup.units.push_back(state);
        if (type.kind == units::UnitKind::squadron)
            setup.squadrons.push_back(checked(scenario_detail::squadron_craft(
                type, tables, state, yaw, setup, std::to_string(i), labels)));
    }
    const auto ai = checked(eawr::platform::live_ai(start, field.map, tables, files));
    if (ai.players != std::vector<tac::PlayerId>{1, 2}) throw std::runtime_error("expected two computer players");
    auto world = checked(tac::TacticalSession::create(setup, content.sensors, content.durability,
        content.motion, std::nullopt, content.combat, {}, content.abilities, {}, sk::map_box(field.map)));
    auto session = checked(ai.scripts->wrap(std::move(world)));
    std::vector<std::uint8_t> hashes;
    Contact contact;
    auto live = session.world().units();
    contact.positions(0, live);
    for (;;) {
        std::array<bool, 2> present{};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            auto& slot = fight.slots[i];
            slot.alive = std::any_of(live.begin(), live.end(), [&](const auto& u) { return u.entity_id == ids[i]; });
            if (slot.alive) present[slot.side - 1] = true;
        }
        if (!present[0] || !present[1] || session.completed_tick() >= limit) break;
        const auto tick = checked(session.step(executor));
        hashes.insert(hashes.end(), tick.state_sha256.begin(), tick.state_sha256.end());
        live = session.world().units();
        contact.positions(session.completed_tick(), live);
        contact.events(tick.world.snapshot->combat_events(), tick.world.snapshot->events());
    }
    report(tally(fight.slots), session.completed_tick(), eawr::sim::sha256_hex(hashes), &session.world(), &contact);
}

inline cp::CampaignSetupOptions stock_options(dg::GalacticData& data, const units::GalacticTypeTable& types,
                                              const std::array<std::string, 2>& factions, const Arena& field) {
    dg::Campaign campaign;
    campaign.name = "Calibration";
    campaign.planets.push_back(field.planet);
    campaign.locations = campaign.planets;
    campaign.starting_active_player = factions[0];
    cp::CampaignSetupOptions options;
    for (gc::PlayerId side : {1U, 2U}) {
        const auto& faction = factions[side - 1];
        campaign.starting_tech_levels.push_back({faction, 0});
        campaign.max_tech_levels.push_back({faction, 0});
        options.players.push_back({{side, side, 0}, faction, true});
        options.seats.push_back({gc::SeatId{side}, side, gc::SeatKind::ai, side, true, 0});
    }
    for (const auto& faction : data.factions) if (faction.is_neutral.value_or(false)) {
        options.players.push_back({{3, 3, 0}, faction.name, true});
        break;
    }
    for (const auto& type : types.types) options.types.push_back({eawr::battle::type_id(type.name), type.name});
    std::sort(options.types.begin(), options.types.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    data.campaigns.push_back(campaign);
    return options;
}

inline void predict(Fight fight, const cp::CampaignSetupPlan& plan, const eawr::vfs::Vfs& files,
                    const eawr::data::Catalog& catalog, const dg::GalacticData& data,
                    const units::GalacticTypeTable& types, const std::shared_ptr<const cp::AutoResolverInputs>& inputs,
                    const eawr::sim::PartitionExecutor& executor) {
    auto setup = plan.galaxy();
    setup.fleet_control.reset();
    setup.rules.fiscal_cycle_frames = 0;
    setup.player_economy.emplace();
    for (const auto& player : setup.players)
        setup.player_economy->players.push_back({player.player_id, {}, {}, 0, 0});
    cp::ConflictRecord conflict;
    conflict.planet = setup.planets.at(0).id;
    conflict.invader = 1;
    conflict.defender = 2;
    setup.planets.front().owner = conflict.defender;
    EntityId next = conflict.planet + 1;
    conflict.id = next++;
    std::vector<EntityId> ids;
    for (gc::PlayerId side : {1U, 2U}) {
        gc::Fleet fleet{next++, side, conflict.planet, {}};
        for (std::size_t i = 0; i < fight.slots.size(); ++i) {
            if (fight.slots[i].side != side) continue;
            const auto& type = *fight.roster[i].type;
            const auto binding = eawr::battle::type_id(type.id);
            const auto id = next++;
            ids.push_back(id);
            if (type.kind == units::UnitKind::station) {
                conflict.station = id;
                conflict.station_type = binding;
                conflict.station_level = type.base_level;
                conflict.forces.push_back({id, binding, side, conflict.planet});
            } else {
                fleet.members.push_back({id, binding});
                conflict.forces.push_back({id, binding, side, fleet.id});
            }
        }
        if (!fleet.members.empty()) setup.fleets.push_back(std::move(fleet));
    }
    conflict.tactical.first_free_entity_id = next;
    const auto galaxy = checked(gc::GalacticSession::create(setup));
    const auto snapshot = galaxy.snapshot();
    // Advance the resolver display clock without stepping campaign production or movement.
    std::int64_t elapsed = 0;
    auto adapters = checked(cp::make_stock_auto_resolver(files, catalog, data, types, plan, {},
        [&](const gc::GalacticSnapshot&) { return eawr::core::Result<Fixed>::success(whole(elapsed)); },
        nullptr, inputs));
    for (; elapsed < 3600; ++elapsed) {
        const auto answer = checked(adapters.resolve(conflict, *snapshot, executor, {cp::ConflictRoute::instant_auto}));
        if (!answer) continue;
        for (std::size_t i = 0; i < ids.size(); ++i) {
            fight.slots[i].alive = ids[i] == conflict.station ? answer->result.station_level != 0
                : !std::binary_search(answer->destroyed.begin(), answer->destroyed.end(), ids[i]);
        }
        auto result = tally(fight.slots);
        result.winner = answer->result.winner;
        report(result, 0, {});
        return;
    }
    throw std::runtime_error("stock solver did not finish");
}

inline void describe(const Pool& pool, const units::UnitTables& tables, const units::GalacticTypeTable& types,
                     const dg::GalacticData& data, const Arena& field) {
    std::vector<std::uint8_t> bytes;
    for (const auto& digest : {units::content_identity(tables), units::galactic_content_identity(types),
                               dg::content_identity(data)})
        bytes.insert(bytes.end(), digest.begin(), digest.end());
    for (const auto& digest : {field.map.map_sha256, field.map.ai_data_digest, field.map.script_manifest_digest})
        bytes.insert(bytes.end(), digest.begin(), digest.end());
    std::cout << "{\"data\":" << json_quote(eawr::sim::sha256_hex(bytes))
              << ",\"version\":" << json_quote(eawr::core::build_identity()) << ",\"types\":[";
    bool comma = false;
    for (const auto& [name, entry] : pool) {
        const auto& type = *entry.type;
        if (comma) std::cout << ',';
        comma = true;
        std::cout << "{\"name\":" << json_quote(name) << ",\"cost\":" << entry.cost
                  << ",\"station\":" << (type.kind == units::UnitKind::station)
                  << ",\"hero\":" << entry.hero
                  << ",\"carrier\":" << (type.spawner && !type.spawner->starting.empty())
                  << ",\"categories\":[";
        for (std::size_t i = 0; i < type.category_mask.size(); ++i)
            std::cout << (i ? "," : "") << json_quote(type.category_mask[i]);
        std::cout << "]}";
    }
    std::cout << "]}" << std::endl;
}

inline int run(int argc, const char* const argv[]) {
    if (argc < 3) throw std::runtime_error("expected catalog, fight or stock");
    const std::string mode(argv[2]);
    std::filesystem::path root, mod;
    std::uint64_t workers = 1, ticks = 18000;
    for (int i = 3; i < argc; i += 2) {
        if (i + 1 >= argc) throw std::runtime_error("missing calibration option value");
        const std::string flag(argv[i]);
        if (flag == "--game-root") root = argv[i + 1];
        else if (flag == "--mod-root") mod = argv[i + 1];
        else if (flag == "--workers") workers = number(argv[i + 1]);
        else if (flag == "--ticks") ticks = number(argv[i + 1]);
        else throw std::runtime_error("unknown calibration option");
    }
    if (root.empty() || (mode != "catalog" && mode != "fight" && mode != "stock")
        || (mode == "fight" && (!ticks || ticks > tac::max_ticks))
        || (workers != 1 && workers != 2 && workers != 4 && workers != 8))
        throw std::runtime_error("invalid calibration mode, game root, tick limit or worker count");
    auto roots = eawr::vfs::mod_chain_roots(mod);
    roots.emplace_back("expansion", root / "corruption" / "Data");
    roots.emplace_back("base", root / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& manifest : checked(eawr::vfs::resolve_manifest_chain(roots))) mounts.push_back(std::move(manifest.mount));
    const auto files = checked(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = checked(eawr::data::load_catalog_strict(files,
        mod.empty() ? eawr::data::Profile::foc : eawr::data::Profile::remake));
    const auto& catalog = loaded.catalog;
    auto data = checked(dg::load_galactic_data(files, catalog));
    const auto types = units::galactic_type_table(catalog);
    eawr::scene::VfsAssetCache cache(files);
    units::LoadInput input;
    input.catalog = &catalog;
    input.filesystem = &files;
    input.model = cache.access().model;
    for (const auto& type : types.types) {
        if (type.can_participate_in_space == false || type.squadron_member.value_or(false)) continue;
        if (eawr::core::iequals(type.object_class, "SpaceUnit") || eawr::core::iequals(type.object_class, "Squadron")
            || eawr::core::iequals(type.object_class, "StarBase")) input.types.push_back(type.name);
    }
    if (input.types.empty()) throw std::runtime_error("no space types");
    std::sort(input.types.begin(), input.types.end());
    const auto tables = checked(units::load_unit_tables(input));
    // Use the ordinary skirmish exclusion policy. A broken unrelated mod unit
    // must neither abort the entire catalog nor become an unarmed opponent.
    std::vector<eawr::core::Diagnostic> diagnostics;
    auto content = checked(eawr::skirmish::session_content(tables, {}, {}, units::ContentErrors::skip_object, &diagnostics));
    const auto rejected = eawr::skirmish::skipped_type_ids(diagnostics);
    std::map<std::string, std::int64_t> hero_ships;
    for (const auto& hero : types.types) {
        if (!hero.named_hero.value_or(false) || hero.unique_space_unit.empty()) continue;
        const auto* ship = tables.find(hero.unique_space_unit);
        if (ship) hero_ships.try_emplace(ship->id, hero.build_cost_credits.value_or(Fixed{}).trunc_to_integer());
    }
    Pool pool;
    for (const auto& name : input.types) {
        const auto* type = tables.find(name);
        if (!type || type->kind == units::UnitKind::craft
            || std::binary_search(rejected.begin(), rejected.end(), type->id)) continue;
        if (type->kind == units::UnitKind::squadron ? type->members.empty() : !type->hull || type->hull->raw() <= 0) continue;
        if (type->kind == units::UnitKind::station && !type->base_level) continue;
        auto cost = type->build_cost_credits > 0 ? type->build_cost_credits
            : type->score_cost_credits.value_or(Fixed{}).trunc_to_integer();
        const auto hero = hero_ships.find(type->id);
        if (cost <= 0 && hero != hero_ships.end()) cost = hero->second;
        if (cost > 0) pool.emplace(name, Entry{type, cost, type->named_hero || type->team_named_hero || hero != hero_ships.end()});
    }
    const auto field = arena(data, files, catalog, tables);
    describe(pool, tables, types, data, field);
    if (mode == "catalog") return 0;
    std::array<std::string, 2> factions;
    std::size_t count = 0;
    for (const auto& faction : field.map.factions) {
        if (faction.playable && !faction.neutral && !faction.basic_ai.empty() && data.faction(faction.name))
            factions[count++] = faction.name;
        if (count == factions.size()) break;
    }
    if (count != 2) throw std::runtime_error("need two playable factions with AI profiles");
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    if (mode == "stock") {
        auto options = stock_options(data, types, factions, field);
        std::optional<cp::CampaignSetupPlan> plan;
        std::shared_ptr<const cp::SharedUnitTables> shared;
        std::shared_ptr<const cp::AutoResolverInputs> inputs;
        for (std::string line; std::getline(std::cin, line);) {
            auto fight = request(line, pool);
            // The resolver reads its RNG seed from the plan inside its prepared
            // inputs. Only the unit tables are shared across different seeds.
            if (!plan || plan->galaxy().seed != fight.seed) {
                options.seed = fight.seed;
                plan.emplace(checked(cp::plan_campaign_setup(data, types, "Calibration", options)));
                if (!shared) shared = checked(cp::prepare_shared_unit_tables(files, catalog, *plan));
                inputs = checked(cp::prepare_auto_resolver_inputs(files, catalog, data, types, *plan, shared));
            }
            predict(std::move(fight), *plan, files, catalog, data, types, inputs, executor);
        }
    } else {
        std::vector<tac::TypeId> visible;
        for (const auto& type : tables.units) visible.push_back(eawr::battle::type_id(type.id));
        content.sensors = eawr::skirmish::revealed_sensor_table(visible);
        const auto identity = units::content_identity(tables);
        for (std::string line; std::getline(std::cin, line);)
            battle(request(line, pool), tables, content, identity, factions, field, files, executor, ticks);
    }
    return 0;
}
} // namespace sim_headless::calibration

int sim_headless::run_calibration(int argc, const char* const argv[]) {
    try {
        return calibration::run(argc, argv);
    } catch (const std::exception& error) {
        std::cerr << "calibration: " << error.what() << '\n';
        return 1;
    }
}
