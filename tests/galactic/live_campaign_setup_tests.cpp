#include <exception>
#include <initializer_list>
#include "../support/env.hpp"
#include "eawr/vfs/vfs.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/start_owners.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/campaign/debug_console_live.hpp"
#include "eawr/sim/galactic/debug_console.hpp"
#include "eawr/campaign/starting_forces.hpp"
#include "eawr/campaign/tactical_return_live.hpp"
#include "eawr/campaign/auto_resolve_live.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/campaign/galactic_ai_services.hpp"
#include "../../src/platform/galactic/save_repository.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/core/gc_load_trace.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/agreed_campaign.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/fleet_intelligence.hpp"
#include "eawr/sim/galactic/control.hpp"
#include "galactic/fleet_traits.hpp"
#include "galactic/planet_hud.hpp"
#include "galactic/ground_roster.hpp"
#include "eawr/presentation/ui/campaign_setup.hpp"
#include "eawr/data/ui/command_bar.hpp"
#include "eawr/data/ui/shell_anchors.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <regex>
#include "../support/temp_dir.hpp"
#include "eawr/sim/galactic/production.hpp"
#include "eawr/sim/galactic/ability_host.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace eawr::campaign {
core::Result<void> test_reference_validate_live_campaign_seats(const data::galactic::GalacticData&,
    std::span<const CampaignPlayerBinding>, std::span<const sim::galactic::Seat>);
}
// Compile the same load-only providers with the pre-memo offer body for full-output comparison.
// The renamed entry points are test-only and do not alter the production library.
#define EAWR_TEST_LEGACY_OFFER 1
#define resolve_structure_requirements test_reference_resolve_structure_requirements
#define validate_live_campaign_seats test_reference_validate_live_campaign_seats
#define prepare_live_campaign_services test_reference_prepare_live_campaign_services
#include "../../src/campaign/live_setup.cpp"
#undef prepare_live_campaign_services
#undef validate_live_campaign_seats
#undef resolve_structure_requirements
#undef EAWR_TEST_LEGACY_OFFER

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
using galactic_test::expect;
bool control_sources_match(const gc::GalacticSnapshot& snapshot) {
    if (!snapshot.control()) return false;
    auto projected = *snapshot.control(); projected.ability_sources.clear();
    for (const auto& actor : snapshot.actor_records()) gc::update_control_actor(projected, actor);
    return projected.ability_sources == snapshot.control()->ability_sources;
}
std::optional<std::string> game_root() {
    return eawr::testing::game_root();
}
void production_domains(const gc::GalacticSetup& setup, const cp::CampaignSetupPlan& plan) {
    std::set<std::string> orbital_companies;
    for (const auto& planet : setup.production->planets) for (const auto& offer : planet.offers) {
        const auto* type = plan.original_type(offer.type);
        if (!type) throw std::runtime_error("production domain requires its original type");
        const bool priced = type->build_cost_credits && type->build_cost_credits->raw() >= eawr::sim::math::Fixed::scale;
        const bool structure = std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_GROUND_STRUCTURE") != type->behavior.end();
        const bool ground = priced && (type->required_ground_base_level.value_or(0) != 0 || structure);
        expect(offer.domain == (ground ? gc::ProductionDomain::ground : gc::ProductionDomain::space),
            "root build domain follows authored ground construction, independent of company representation");
        if (!ground && priced && std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_GROUND_COMPANY") != type->behavior.end())
            orbital_companies.insert(type->name);
    }
    expect(orbital_companies.contains("Probe_Droid_Team") && orbital_companies.contains("Darth_Team_Executor"),
        "root offers both reported companies in the space production domain");
    for (const auto& name : orbital_companies) std::cout << "orbital company " << name << '\n';
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto created = gc::GalacticSession::create(setup);
        if (!created) throw std::runtime_error(eawr::core::format_diagnostic(created.error()));
        auto session = std::move(created).value();
        std::vector<std::string> hashes;
        for (int tick = 0; tick < 3; ++tick) {
            auto step = session.step(executor);
            if (!step) throw std::runtime_error(eawr::core::format_diagnostic(step.error()));
            hashes.push_back(step.value().state_hash.get());
        }
        for (const auto& row : session.snapshot()->production_offers()) {
            const auto* type = plan.original_type(row.type);
            if (type && orbital_companies.contains(type->name))
                expect(row.domain == gc::ProductionDomain::space, "published company choice preserves the orbital domain");
        }
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "production domains remain deterministic on 1/2/4/8 workers");
    }
}
void structure_slot_counter(cp::CampaignRoot campaign, const cp::CampaignSetupPlan& plan,
    const cp::CampaignSetupOptions& options) {
    namespace hud = eawr::viewer::galactic;
    const auto local = *options.solo_reference_human;
    auto initial = campaign.game()->galaxy().snapshot();
    const auto offers = initial->production_offers();
    const auto mining = std::find_if(offers.begin(), offers.end(), [&](const auto& row) {
        const auto* type = plan.original_type(row.type);
        return row.player == local && row.domain == gc::ProductionDomain::ground
            && row.kind == gc::ProductionKind::structure && row.admission == gc::ProductionAdmission::allowed
            && type && type->name == "Empire_Ground_Mining_Facility";
    });
    if (mining == offers.end()) throw std::runtime_error("stock local mining offer missing");
    const auto planet = mining->planet;
    const auto type = mining->type;
    const auto facts = [&](const auto& snapshot) {
        const auto observations = snapshot->observations();
        const auto observation = std::find_if(observations.begin(), observations.end(), [&](const auto& row) {
            return row.player == local && row.planet == planet;
        });
        const auto& producers = snapshot->production()->planets;
        const auto producer = std::find_if(producers.begin(), producers.end(), [&](const auto& row) { return row.planet == planet; });
        if (observation == observations.end() || producer == producers.end())
            throw std::runtime_error("stock owned planet HUD inputs missing");
        return hud::observed_hud_facts(*observation, nullptr, &*producer, local, {});
    };
    const auto before = facts(initial);
    expect(before.structures_known && before.structures.has_value(), "stock local structure count is known");
    // WGEP-179: the player's planets carry base income and paying trade from the start; the mine bought later follows them.
    using IncomeKind = gc::PlanetIncomeForecast::Line::Kind;
    const auto income_order = [](const auto& snapshot, gc::PlanetId id) {
        std::vector<std::pair<IncomeKind, eawr::sim::EntityId>> out;
        for (const auto& row : snapshot->income()->modifier_order)
            if (row.planet == id) out.emplace_back(static_cast<IncomeKind>(row.kind), row.source);
        return out;
    };
    std::size_t own_planets{}, trading_planets{};
    for (const auto& row : initial->economy_forecast()->planets) {
        const auto owned = std::find_if(initial->planets().begin(), initial->planets().end(), [&](const auto& value) { return value.id == row.planet; });
        if (owned == initial->planets().end() || owned->owner != local) continue;
        const auto order = income_order(initial, row.planet);
        const auto has = [&](IncomeKind kind) { return std::any_of(order.begin(), order.end(), [&](const auto& entry) { return entry.first == kind; }); };
        const bool trades = row.trade && row.trade->raw() != 0;
        ++own_planets; trading_planets += trades ? 1U : 0U;
        expect(has(IncomeKind::base) && has(IncomeKind::trade) == trades, "an owned stock planet starts with its base income and trade entries");
    }
    expect(own_planets != 0, "the stock player owns planets");
    const auto start_order = income_order(initial, planet);
    if (!before.structures) throw std::runtime_error("stock local structure knowledge missing");
    const auto initial_roster = hud::ground_roster(*initial, local, planet);
    expect(initial_roster.structures.size() == *before.structures,
        "initial filled structure icon slots match the HUD facts");
    const auto seat = std::find_if(options.seats.begin(), options.seats.end(), [&](const auto& row) { return row.player == local; });
    auto started = eawr::platform::LiveGameSession::start(std::move(campaign),
        {.workers = 2, .pacing = eawr::platform::LiveGameSession::Pacing::driven});
    if (!started) throw std::runtime_error(eawr::core::format_diagnostic(started.error()));
    auto& live = *started.value();
    live.submit(gc::GameCommand{{0, seat->seat_id, 1}, gc::ProductionCommand{planet, type,
        gc::ProductionAction::buy, gc::ProductionDomain::ground, 0}});
    std::shared_ptr<const gc::GalacticSnapshot> completed;
    for (std::uint64_t tick = 1; tick <= 10000; ++tick) {
        live.advance_to(tick);
        if (!live.wait_for(tick, std::chrono::seconds(30))) throw std::runtime_error("stock mining completion timed out");
        auto snapshot = live.frame().latest;
        const auto after = facts(snapshot);
        if (after.structures && before.structures && *after.structures == *before.structures + 1) {
            live.advance_to(tick + 1);
            if (!live.wait_for(tick + 1, std::chrono::seconds(30))) throw std::runtime_error("next mining snapshot timed out");
            completed = live.frame().latest; break;
        }
    }
    live.stop();
    expect(completed != nullptr && !live.failure() && live.rejected_orders().empty(), "stock mining completes through the live campaign publication");
    if (!completed) return;
    const auto after = facts(completed);
    expect(after.structures_known && after.structures == std::optional(*before.structures + 1)
        && after.ground_capacity == before.ground_capacity,
        "completion preserves structure knowledge and authored ground capacity");
    const auto roster = hud::ground_roster(*completed, local, planet);
    expect(roster.structures.size() == *after.structures
        && roster.structure_capacity == static_cast<std::size_t>(*after.ground_capacity),
        "focused roster and HUD count the same structures once");
    std::set<eawr::sim::EntityId> ids;
    std::size_t new_mines{};
    for (const auto& structure : roster.structures) {
        expect(ids.insert(structure.id).second, "filled structure slot identities are unique");
        if (structure.type == type && std::none_of(initial_roster.structures.begin(), initial_roster.structures.end(),
            [&](const auto& old) { return old.id == structure.id; })) ++new_mines;
    }
    expect(new_mines == 1 && roster.structures.size() == initial_roster.structures.size() + 1,
        "one completed ground structure fills exactly one additional icon slot");
    auto mined_order = start_order;
    for (const auto& structure : roster.structures)
        if (structure.type == type && std::none_of(initial_roster.structures.begin(), initial_roster.structures.end(),
            [&](const auto& old) { return old.id == structure.id; })) mined_order.emplace_back(IncomeKind::source, structure.id);
    expect(income_order(completed, planet) == mined_order, "the bought stock mine is the last income entry of its planet");
    std::cout << "income-order own planets=" << own_planets << " trading=" << trading_planets
        << " entries on the mining planet=" << mined_order.size() << '\n';
    std::cout << "slot-counter before=" << *before.structures << " after=" << *after.structures
        << " capacity=" << *after.ground_capacity << " tick=" << completed->completed_tick() << '\n';
}
// RCC-101 / RCC-117: exercise the authored stock galaxy and its journal on every worker count.
void stock_console_orders(const cp::CampaignSetupPlan& plan, const cp::CampaignSetupServices& services,
    const cp::CampaignSetupOptions& options) {
    const auto player = *options.solo_reference_human;
    const auto seat = std::find_if(options.seats.begin(), options.seats.end(), [player](const auto& row) { return row.player == player; });
    if (seat == options.seats.end()) throw std::runtime_error("stock console human seat missing");
    const auto configure = [plan](cp::GameSession& game) { return cp::bind_stock_debug_console_verbs(game, plan); };
    const auto roundtrip = [&](cp::GameSession& game) {
        namespace ck = eawr::checkpoint;
        const auto identities = ck::game_identities(game.galaxy().setup());
        const auto bytes = ck::save_game_checkpoint(game, identities).value();
        ck::GameLoadOptions load; load.configure_session = configure;
        for (const auto workers : eawr::platform::determinism_worker_counts()) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto replay = ck::replay_game_checkpoint_for_testing(bytes, identities, load, executor).value();
            auto restored = ck::load_game_checkpoint(bytes, identities, load, executor).value();
            expect(replay.session.state_sha256() == game.state_sha256() && restored.session.state_sha256() == game.state_sha256(),
                "stock console live, replay and restore hashes agree");
        }
    };
    const eawr::sim::InlineExecutor serial;
    {
        auto root = cp::CampaignRoot::create(plan, services).value(); auto& game = *root.game();
        if (!configure(game)) throw std::runtime_error("stock debug binding failed");
        const auto snapshot = game.galaxy().snapshot();
        const auto offers = snapshot->production_offers();
        const auto offer = std::find_if(offers.begin(), offers.end(), [player](const auto& row) {
            return row.player == player && row.admission == gc::ProductionAdmission::allowed && row.seconds
                && gc::production_frames(*row.seconds) && gc::production_frames(*row.seconds).value() > 2;
        });
        if (offer == offers.end()) throw std::runtime_error("stock console needs an available build offer");
        const auto planet = offer->planet; const auto domain = offer->domain;
        if (!game.submit({{0, seat->seat_id, 1}, gc::ProductionCommand{planet, offer->type, gc::ProductionAction::buy, domain, 0, {}}}))
            throw std::runtime_error("stock build order refused");
        (void)game.step(serial).value();
        const auto before = game.galaxy().snapshot();
        const auto& producers = before->production()->planets;
        const auto producer = std::find_if(producers.begin(), producers.end(), [planet](const auto& row) { return row.planet == planet; });
        if (producer == producers.end() || producer->queues[static_cast<std::size_t>(domain)].empty())
            throw std::runtime_error("stock build did not enter its queue");
        const auto build = producer->queues[static_cast<std::size_t>(domain)].front().build_id;
        if (!game.submit({{1, seat->seat_id, 2}, gc::encode_debug_verb(gc::DebugCompleteArgs{player})}))
            throw std::runtime_error("stock complete order refused");
        (void)game.step(serial).value();
        const auto& after = game.galaxy().snapshot()->production()->planets;
        const auto updated = std::find_if(after.begin(), after.end(), [planet](const auto& row) { return row.planet == planet; });
        expect(updated != after.end() && std::none_of(updated->queues[static_cast<std::size_t>(domain)].begin(),
            updated->queues[static_cast<std::size_t>(domain)].end(), [build](const auto& row) { return row.build_id == build; }),
            "RCC-101 stock queue front completed");
        roundtrip(game);
    }
    {
        auto root = cp::CampaignRoot::create(plan, services).value(); auto& game = *root.game();
        if (!configure(game)) throw std::runtime_error("stock debug binding failed");
        const auto initial = game.galaxy().snapshot();
        if (!initial->victory()) throw std::runtime_error("stock victory monitor missing");
        const auto& relations = initial->control() ? initial->control()->relations : initial->victory()->context.relations;
        std::vector<eawr::sim::EntityId> enemies;
        for (const auto& actor : initial->actor_records()) {
            const bool enemy = actor.owner != player && std::any_of(relations.begin(), relations.end(),
                [&](const auto& row) { return row.player == player && row.other == actor.owner && !row.allied; });
            const bool location = std::any_of(initial->planets().begin(), initial->planets().end(),
                [&](const auto& row) { return row.id == actor.id; }) ||
                std::any_of(initial->routes().begin(), initial->routes().end(), [&](const auto& row) { return row.id == actor.id; });
            if (enemy && !location && !actor.dead && !actor.delete_pending) enemies.push_back(actor.id);
        }
        expect(!enemies.empty(), "RCC-117 stock campaign supplies enemy units");
        if (!game.submit({{0, seat->seat_id, 1}, gc::encode_debug_verb(gc::DebugVictoryArgs{player})}))
            throw std::runtime_error("stock victory order refused");
        (void)game.step(serial).value();
        const auto result = game.galaxy().snapshot();
        expect(std::none_of(result->actor_records().begin(), result->actor_records().end(), [&](const auto& actor) {
            return std::find(enemies.begin(), enemies.end(), actor.id) != enemies.end();
        }), "RCC-117 removes stock enemy units");
        const auto& victory = result->victory();
        expect(victory && victory->pending && victory->pending->player == player && victory->waits == 0,
            "RCC-117 stock pending winner");
        roundtrip(game);
    }
    {
        // #9970: a console spawn of the local player's ship onto a planet that holds an enemy fleet queues the battle prompt
        // like an arrival (the retail test is event-driven; the console spawn is the arrival). Live == replay == restore.
        // The prompt itself is covered end to end in conflict_entry_tests (this root installs no battle services).
        auto root = cp::CampaignRoot::create(plan, services).value(); auto& game = *root.game();
        if (!configure(game)) throw std::runtime_error("stock debug binding failed");
        const auto initial = game.galaxy().snapshot();
        const auto& relations = initial->control() ? initial->control()->relations : initial->victory()->context.relations;
        const auto& access = initial->movement()->access;
        gc::PlanetId planet{}; gc::TypeId type{};
        for (const auto& fleet : initial->fleets()) {
            if (fleet.owner != player || fleet.members.empty() || type) continue;
            type = fleet.members.front().type;
        }
        for (const auto& fleet : initial->fleets()) {
            const bool enemy = fleet.owner != player && std::any_of(relations.begin(), relations.end(),
                [&](const auto& row) { return row.player == player && row.other == fleet.owner && !row.allied; });
            const auto row = std::find_if(access.begin(), access.end(), [&](const auto& value) { return value.player == player && value.planet == fleet.orbit; });
            if (!enemy || fleet.motion.transit || !fleet.orbit || row == access.end() || !row->accessible || !row->potential_conflict) continue;
            const bool own_here = std::any_of(initial->fleets().begin(), initial->fleets().end(),
                [&](const auto& other) { return other.owner == player && other.orbit == fleet.orbit; });
            if (own_here) continue; // the control of the spawn is a planet with no fleet of ours yet
            planet = fleet.orbit; break;
        }
        expect(planet && type, "#9970 stock campaign supplies an enemy fleet planet and a spawnable type");
        if (planet && type) {
            if (!game.submit({{0, seat->seat_id, 1}, gc::encode_debug_verb(gc::DebugSpawnArgs{player, planet, type, 1})}))
                throw std::runtime_error("stock spawn order refused");
            const auto tick = game.step(serial).value();
            expect(std::any_of(tick.galaxy->events().begin(), tick.galaxy->events().end(), [&](const auto& event) {
                return event.kind == gc::GalacticEventKind::movement_conflict && event.value == planet;
            }), "#9970 a console spawn onto an enemy fleet raises the movement conflict of an arrival");
            roundtrip(game);
        }
    }
}

void installed(bool domains_only = false, bool slots_only = false, std::string_view protection_case = {}) {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: stock live campaign requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mount = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        if (!mount) throw std::runtime_error(eawr::core::format_diagnostic(mount.error()));
        mounts.push_back(std::move(mount).value().mount);
    }
    const auto filesystem_owner = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto& filesystem = *filesystem_owner;
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    std::vector<std::pair<std::string, std::int64_t>> authored_tech_targets;
    for (const auto& type : types.types)
        if (type.build_advances_tech_level)
            authored_tech_targets.emplace_back(type.name, *type.build_advances_tech_level);
    std::sort(authored_tech_targets.begin(), authored_tech_targets.end());
    expect(authored_tech_targets == std::vector<std::pair<std::string, std::int64_t>>{
        {"DS_Durasteel", 5}, {"DS_Primary_Hyperdrive", 2}, {"DS_Shield_Gen", 3}, {"DS_Superlaser_Core", 4}},
        "every installed stock Build_Advances_Tech_Level value parses as its numeric target");
    bool installed_stealth_hero_fleet = false, installed_stealth_company = false, lifecycle_checked = false;
    unsigned droid_teams_seen{}, gate_droid_teams_seen{};
    unsigned lifecycle_steps{};
    const bool solo_sources = protection_case == "--solo-protection-sources";
    const bool all_mp = protection_case == "--all-mp-protection-sources";
    std::vector<std::string> campaigns{"Sandbox_Equal_Footing_Underworld", "Sandbox_Equal_Footing_Rebel", "Sandbox_Equal_Footing_Empire"};
    if (solo_sources) {
        campaigns.clear();
        // The active Underworld story still needs its orbital scanner placement
        // provider (#4478). Keep that refusal intact; this case covers authored Tarkin sources.
        for (const auto& source : data.campaigns) {
            if (source.name == "Full_Story_Campaign_Underworld") continue;
            if (std::any_of(source.starting_forces.begin(), source.starting_forces.end(),
                [](const auto& force) { return force.type == "Grand_Moff_Tarkin_Team"; })) campaigns.push_back(source.name);
        }
        expect(!campaigns.empty(), "installed campaigns include authored protection sources");
    }
    if (all_mp) {
        campaigns.clear();
        for (const auto& source : data.campaigns) if (source.is_multiplayer.value_or(false)) campaigns.push_back(source.name);
        expect(campaigns.size() == 6, "installed stock catalog contains all six multiplayer campaigns");
    }
    for (const auto& name : campaigns) {
        if (!protection_case.empty() && !solo_sources && !all_mp && name != "Sandbox_Equal_Footing_Underworld") continue;
        if ((domains_only || slots_only) && std::string_view(name) != "Sandbox_Equal_Footing_Empire") continue;
        const auto* source = data.campaign(name); expect(source != nullptr, "stock family exists"); if (!source) continue;
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool local = faction.name == source->starting_active_player;
            if (local) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
        }
        if (solo_sources && !options.solo_reference_human) {
            for (auto& seat : options.seats) {
                const auto* faction = data.faction(options.players[seat.player - 1].faction);
                if (!faction || !faction->is_playable.value_or(false)) continue;
                options.solo_reference_human = seat.player;
                seat.kind = gc::SeatKind::human; seat.human_side_id = seat.player;
                break;
            }
        }
        std::vector<std::string> originals;
        for (const auto& type : types.types) originals.push_back(type.name);
        std::sort(originals.begin(), originals.end());
        for (const auto& original : originals) options.types.push_back({options.types.size() + 1, original});
        if (all_mp) {
            options.mode = cp::CampaignSetupMode::multiplayer;
            options.solo_reference_human.reset();
            unsigned humans{};
            for (auto& seat : options.seats) {
                const auto* faction = data.faction(options.players[seat.player - 1].faction);
                const bool human = faction && faction->is_playable.value_or(false) && humans < 2;
                if (human) ++humans;
                seat.kind = human ? gc::SeatKind::human : gc::SeatKind::ai;
                seat.human_side_id = human ? seat.player : 0;
            }
            expect(humans == 2, "stock MP campaign prepares two human seats");
            for (const bool heroes : {false, true}) {
                options.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
                options.custom = cp::CampaignCustomOptions{12000, 1, 5, heroes};
                auto plan = cp::plan_live_campaign_setup(filesystem, data, types, name, options, "Normal_Default");
                if (!plan) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(plan.error()));
                auto services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, types, plan.value(), "Normal_Default");
                if (!services) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(services.error()));
                {
                    // GOL-16: a script can ask for a team by a name that only a required module writes, or that it builds at
                    // run time, so every team that can be created is a creation input, named by the campaign or not.
                    std::set<std::string> bound, malformed;
                    for (const auto& row : services.value().stock_starting_forces->bindings) bound.insert(row.original_type);
                    for (const auto& issue : types.issues)
                        if (issue.kind == eawr::data::galactic::IssueKind::bad_value) malformed.insert(issue.owner);
                    std::string missing;
                    for (const auto& option : options.types) {
                        const auto* type = types.find(option.original_type);
                        if (!type || !std::any_of(type->behavior.begin(), type->behavior.end(), [](const auto& token) {
                                return token == "DUMMY_GROUND_COMPANY" || token == "DUMMY_SPACE_FIGHTER_SQUADRON"; })) continue;
                        // A company whose transport is no transport is never built (stock's Luke_Team).
                        if (const auto* transport = types.find(type->company_transport); !type->company_transport.empty()
                            && (!transport || std::find(transport->behavior.begin(), transport->behavior.end(), "TRANSPORT")
                                == transport->behavior.end())) continue;
                        if (cp::campaign_type_creatable(types, type->name) && !malformed.contains(type->name)
                            && !bound.contains(option.original_type)) missing += ' ' + option.original_type;
                    }
                    expect(missing.empty(), "every creatable team is a creation input:" + missing);
                }
                auto created = cp::CampaignRoot::create(plan.value(), services.value());
                if (!created) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(created.error()));
                const auto stock_notes = created.value().load_notes();
                expect(std::none_of(stock_notes.begin(), stock_notes.end(), [](const auto& n) { return n.code == "EAWR-LOAD-1238"; }),
                    "stock curves do not emit duplicate-point notes");
                const auto& setup = created.value().game()->galaxy().setup();
                expect(control_sources_match(*created.value().game()->galaxy().snapshot()),
                    "all stock MP automatic control sources match their live actor identities");
                unsigned sources{};
                for (const auto& force : plan.value().forces()) if (force.original_type == "Grand_Moff_Tarkin_Team") {
                    ++sources;
                    expect(setup.census && std::count_if(setup.census->objects.begin(), setup.census->objects.end(), [&](const auto& row) {
                        return row.original_type == force.type && row.owner == force.owner;
                    }) == 1, "authored Tarkin is placed once, also when MP hero planning references him");
                }
                expect(sources != 0, "each stock MP campaign exercises an authored protection source");
                expect(heroes || plan.value().multiplayer_heroes().empty(), "heroes-off suppresses only the generated hero pass");
                auto prepared = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog,
                    data, types, plan.value(), "Normal_Default");
                if (!prepared) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(prepared.error()));
                expect(prepared.value()->native_ai_installed() && !prepared.value()->native_ai_players().empty(),
                    "stock MP installs faction-authored native AI after typed protection placement");
                static bool resolver_inputs_wiring_checked = false;
                if (!resolver_inputs_wiring_checked) {
                    resolver_inputs_wiring_checked = true;
                    // The auto-resolver inputs are built in the main thread's wait for the space preparation; with tag tracing
                    // (the serial path) they are built inline in the conflict setup. Same prepared campaign either way.
                    const auto prepare_traced = [&](bool serial) {
                        eawr::core::gc_load::trace.begin("resolver_inputs_wiring", true);
                        std::optional<eawr::data::tag_trace::Recording> recording;
                        if (serial) recording.emplace();
                        auto made = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog,
                            data, types, plan.value(), "Normal_Default");
                        if (recording) (void)recording->finish();
                        auto line = eawr::core::gc_load::trace.finish("test");
                        if (!made) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(made.error()));
                        return std::pair{std::move(made).value(), line.value_or(std::string{})};
                    };
                    const auto start_of = [](const std::string& line, const std::string& span) -> std::optional<double> {
                        const auto at = line.find(" " + span + "@");
                        if (at == std::string::npos) return std::nullopt;
                        return std::stod(line.substr(at + span.size() + 2));
                    };
                    const auto overlapped = prepare_traced(false);
                    const auto serial = prepare_traced(true);
                    expect(start_of(overlapped.second, "prep.resolver_inputs.profiles.build")
                        && start_of(serial.second, "prep.resolver_inputs.profiles.build"),
                        "selecting modern at setup prepares the profiles before the first battle");
                    auto& original = eawr::platform::AgreedCampaignAccess::session(*serial.first);
                    const auto ids = eawr::checkpoint::game_identities(original.galaxy().setup());
                    const auto saved = eawr::checkpoint::save_game_checkpoint(original, ids).value();
                    eawr::core::gc_load::trace.begin("modern_checkpoint", true);
                    auto restored = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog,
                        data, types, plan.value(), "Normal_Default", true, {300, 1, 3, 3, 300, 1}, false, saved);
                    const auto trace = eawr::core::gc_load::trace.finish("test").value_or(std::string{});
                    if (!restored) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(restored.error()));
                    expect(start_of(trace, "prep.resolver_inputs.profiles.build").has_value()
                        && restored.value()->state_sha256() == serial.first->state_sha256(),
                        "modern checkpoint prepares profiles during load and restores the saved state");
                    const auto early = start_of(overlapped.second, "prep.resolver_inputs");
                    const auto early_load = start_of(overlapped.second, "prep.resolver_inputs.load_unit_tables");
                    const auto setup_start = start_of(overlapped.second, "prep.ai_usability.conflict_setup");
                    expect(early && early_load && setup_start && *early_load < *setup_start,
                        "the resolver inputs are built before the conflict setup, in the wait for the space preparation");
                    // One unit-table load per prepared campaign: every consumer of the shared load takes it (a lost hit is a silent
                    // slowdown of GC Start). The object-query catalog is built only where world object scripts exist.
                    const auto has_mark = [](const std::string& line, const std::string& mark) { return line.find(" " + mark + "@") != std::string::npos; };
                    expect(start_of(overlapped.second, "prep.shared_unit_tables").has_value(),
                        "the shared unit-table load is made in the wait for the space preparation");
                    expect(has_mark(overlapped.second, "prep.resolver_inputs.unit_tables.shared=hit")
                        && has_mark(overlapped.second, "prep.ai_runtime.selection_content.shared=hit"),
                        "stock GC Start: the resolver inputs and the AI selection content take the shared unit tables (shared=hit)");
                    expect(overlapped.second.find("shared=own") == std::string::npos,
                        "stock GC Start: no consumer of the shared unit tables loads for itself (object-query catalog included)");
                    expect(!start_of(serial.second, "prep.resolver_inputs"), "tag tracing keeps the serial path: no early build step");
                    const auto serial_load = start_of(serial.second, "prep.resolver_inputs.load_unit_tables");
                    const auto serial_setup = start_of(serial.second, "prep.ai_usability.conflict_setup");
                    expect(serial_load && serial_setup && *serial_load >= *serial_setup,
                        "on the serial path the resolver inputs are built inside the conflict setup");
                    expect(overlapped.first->snapshot()->sha256() == serial.first->snapshot()->sha256()
                        && overlapped.first->native_ai_diagnostics() == serial.first->native_ai_diagnostics(),
                        "the early build and the serial build prepare the same campaign");
                }
                std::cout << "MP-protection-inert campaign=" << name << " heroes=" << heroes
                    << " typed_root=passed placed=passed native_ai=installed\n";
            }
            continue;
        }
        if (!protection_case.empty()) {
            auto protection_data = data;
            const bool authored = protection_case == "--authored-protection-source";
            if (authored) {
                const auto selected = std::find_if(protection_data.campaigns.begin(), protection_data.campaigns.end(),
                    [&](const auto& row) { return row.name == source->name; });
                selected->starting_forces.push_back({"Empire", "Coruscant", "Grand_Moff_Tarkin_Team"});
            } else if (!solo_sources) {
                options.mode = cp::CampaignSetupMode::multiplayer;
                options.custom = cp::CampaignCustomOptions{12000, 1, 5, true};
            }
            auto plan = cp::plan_live_campaign_setup(filesystem, protection_data, types, name, options, "Normal_Default");
            if (!plan) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(plan.error()));
            auto services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, protection_data,
                types, plan.value(), "Normal_Default");
            if (!services) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(services.error()));
            std::optional<cp::CampaignHero> tarkin;
            if (authored || solo_sources) {
                expect(plan.value().mode() == cp::CampaignSetupMode::single_player && plan.value().multiplayer_heroes().empty(),
                    "authored protection source prepares without the multiplayer hero path");
                for (const auto& force : plan.value().forces()) if (force.original_type == "Grand_Moff_Tarkin_Team")
                    tarkin = cp::CampaignHero{force.owner, force.planet, force.type, force.original_type};
                expect(tarkin.has_value() || source->is_story_campaign.value_or(false), "authored protection test contains Tarkin or a stock story");
            } else {
                for (const auto& hero : plan.value().multiplayer_heroes()) if (hero.original_type == "Grand_Moff_Tarkin_Team") tarkin = hero;
                expect(tarkin.has_value(), "stock multiplayer plan includes Tarkin with heroes enabled");
            }
            if (authored) {
                // #14030: a solo start with the original rules shows no work for the modern ones; a save made after a switch
                // prepares it while it loads, from the unit tables of that load.
                const auto prepare = [&](std::span<const std::uint8_t> saved) {
                    eawr::core::gc_load::trace.begin("original_rules", true);
                    auto made = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog,
                        protection_data, types, plan.value(), "Normal_Default", true, {300, 1, 3, 3, 300, 1}, false, saved);
                    auto line = eawr::core::gc_load::trace.finish("test").value_or(std::string{});
                    if (!made) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(made.error()));
                    return std::pair{std::move(made).value(), std::move(line)};
                };
                const auto fresh = prepare({});
                expect(fresh.second.find("prep.resolver_inputs.type_loop@") != std::string::npos
                    && fresh.second.find("prep.resolver_inputs.profiles") == std::string::npos
                    && fresh.second.find("prep.resolver_inputs.land_profiles") == std::string::npos
                    && fresh.second.find("prep.resolver_inputs.difficulty") == std::string::npos,
                    "a campaign with the original rules loads without the modern preparation");
                auto& game = eawr::platform::AgreedCampaignAccess::session(*fresh.first);
                const auto seat = std::find_if(options.seats.begin(), options.seats.end(),
                    [](const auto& row) { return row.kind == gc::SeatKind::human; });
                expect(seat != options.seats.end(), "the solo campaign has a human seat");
                if (seat != options.seats.end()) {
                    const eawr::platform::ThreadWorkerAdapter workers(2);
                    gc::SetAutoResolve change;
                    change.selection.solver = gc::AutoResolveSolverId::modern;
                    change.selection.version = gc::auto_resolve_modern_version;
                    if (auto sent = game.submit({{game.completed_tick(), seat->seat_id, 1}, change}); !sent)
                        throw std::runtime_error(eawr::core::format_diagnostic(sent.error()));
                    if (auto stepped = game.step(workers); !stepped)
                        throw std::runtime_error(eawr::core::format_diagnostic(stepped.error()));
                    const auto* late = game.modern_auto_resolver_inputs();
                    expect(late != nullptr, "the switch takes effect during play");
                    if (late) static_cast<void>(cp::auto_resolver_land_profiles(*late)); // both sides; its thread writes no span into the next trace
                    const auto saved = eawr::checkpoint::save_game_checkpoint(game,
                        eawr::checkpoint::game_identities(game.galaxy().setup())).value();
                    const auto restored = prepare(saved);
                    expect(restored.second.find("prep.resolver_inputs.profiles.build@") != std::string::npos
                        && restored.second.find("prep.resolver_inputs.profiles.sizes@") != std::string::npos
                        && restored.second.find("prep.resolver_inputs.land_profiles.build@") != std::string::npos
                        && restored.second.find("prep.resolver_inputs.profiles.unit_tables@") == std::string::npos,
                        "a save with the modern rules prepares them at load, from the tables of that load");
                    const auto* loaded = eawr::platform::AgreedCampaignAccess::session(*restored.first).modern_auto_resolver_inputs();
                    expect(late && loaded && cp::auto_resolver_profiles(*late) == cp::auto_resolver_profiles(*loaded)
                        && !cp::auto_resolver_land_profiles(*late).types.empty()
                        && cp::auto_resolver_land_profiles(*late) == cp::auto_resolver_land_profiles(*loaded),
                        "the profiles after a switch equal the profiles of a load");
                }
            }
            auto created = cp::CampaignRoot::create(plan.value(), services.value());
            if (!created) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(created.error()));
            const auto& setup = created.value().game()->galaxy().setup();
            if (tarkin) {
                expect(setup.census && std::any_of(setup.census->objects.begin(), setup.census->objects.end(), [&](const auto& row) {
                    return row.original_type == tarkin->original_type_id && row.owner == tarkin->player && row.planet == tarkin->home;
                }), "Tarkin is placed at his authored or planned multiplayer location");
                const auto child = std::find_if(options.types.begin(), options.types.end(),
                    [](const auto& row) { return row.original_type == "Grand_Moff_Tarkin"; });
                expect(child != options.types.end() && setup.census && std::any_of(setup.census->objects.begin(), setup.census->objects.end(),
                    [&](const auto& row) { return row.original_type == child->id && row.owner == tarkin->player && row.planet == tarkin->home; }),
                    "Tarkin's nested actor is placed with its original identity");
                const auto snapshot = created.value().game()->galaxy().snapshot();
                bool has_protection{}, has_transition{};
                if (child != options.types.end()) for (const auto& row : snapshot->control()->ability_sources) {
                    if (row.type != child->id || row.owner != tarkin->player || row.planet != tarkin->home) continue;
                    const auto profile = std::find_if(snapshot->control()->ability_types.begin(), snapshot->control()->ability_types.end(),
                        [&](const auto& value) { return value.type == row.type; });
                    if (profile == snapshot->control()->ability_types.end() || row.ability >= profile->abilities.size()) continue;
                    const auto& ability = profile->abilities[row.ability];
                    has_protection |= ability.protection;
                    has_transition |= !ability.protection && ability.multiplier == eawr::sim::math::Fixed::from_ratio(1, 4).value();
                }
                expect(has_protection && has_transition, "Tarkin's nested actor supplies separate protection and direct-quarter-time sources");
            }
            expect(control_sources_match(*created.value().game()->galaxy().snapshot()),
                "every authored/story/MP control source follows the placed actor");
            if (authored || protection_case == "--mp-hero-protection-live") {
                const eawr::platform::ThreadWorkerAdapter executor(1);
                for (unsigned gate_tick = 0; gate_tick < 3; ++gate_tick) {
                    auto stepped = created.value().game()->step(executor);
                    if (!stepped) throw std::runtime_error(eawr::core::format_diagnostic(stepped.error()));
                    expect(control_sources_match(*created.value().game()->galaxy().snapshot()),
                        "automatic control source ledger remains bound after campaign ticks");
                }
            }
            if (protection_case == "--mp-heroes-tarkin" && tarkin) {
                for (const bool galactic_production : {false, true}) {
                    auto behavior_data = data;
                    for (const auto& home : plan.value().homes()) if (home.planet) {
                        auto planet = std::find_if(behavior_data.planets.begin(), behavior_data.planets.end(),
                            [&](const auto& row) { return row.name == home.original_type; });
                        if (planet == behavior_data.planets.end()) throw std::runtime_error("MP home authoring missing");
                        std::erase(planet->behaviors, "PRODUCTION"); std::erase(planet->galactic_behaviors, "PRODUCTION");
                        if (galactic_production) planet->galactic_behaviors.push_back("PRODUCTION");
                    }
                    auto behavior_plan = cp::plan_live_campaign_setup(filesystem, behavior_data, types, name, options, "Normal_Default");
                    if (!behavior_plan) throw std::runtime_error(eawr::core::format_diagnostic(behavior_plan.error()));
                    auto behavior_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, behavior_data,
                        types, behavior_plan.value(), "Normal_Default");
                    if (!behavior_services) throw std::runtime_error(eawr::core::format_diagnostic(behavior_services.error()));
                    auto behavior_root = cp::CampaignRoot::create(behavior_plan.value(), behavior_services.value());
                    if (!behavior_root) throw std::runtime_error(eawr::core::format_diagnostic(behavior_root.error()));
                    const auto& objects = behavior_root.value().game()->galaxy().setup().census->objects;
                    const bool placed = std::any_of(objects.begin(), objects.end(), [&](const auto& row) {
                        return row.original_type == tarkin->original_type_id && row.owner == tarkin->player;
                    });
                    expect(placed == galactic_production,
                        "MP heroes need authored production behavior, including the galactic-only behavior list");
                }
            }
            std::cout << "protection-live campaign=" << name << " mode=" << (solo_sources || authored ? "solo" : "MP")
                << " authored_tarkin=" << tarkin.has_value() << " prepared=passed placed=passed\n";
            if (solo_sources) continue;
            return;
        }
        auto planned = cp::plan_live_campaign_setup(filesystem, data, types, name, options, "Normal_Default");
        if (!planned) throw std::runtime_error(eawr::core::format_diagnostic(planned.error()));
        if (source->name == "Sandbox_Equal_Footing_Underworld") {
            auto omitted = data;
            for (auto& faction : omitted.factions) if (faction.name == source->starting_active_player)
                faction.benefits_from_corruption.reset();
            const auto omission_plan = cp::plan_live_campaign_setup(filesystem, omitted, types, name, options, "Normal_Default");
            if (!omission_plan) throw std::runtime_error(eawr::core::format_diagnostic(omission_plan.error()));
            const auto omission_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, omitted, types,
                omission_plan.value(), "Normal_Default");
            if (!omission_services) throw std::runtime_error(eawr::core::format_diagnostic(omission_services.error()));
            expect(std::count_if(omission_services.value().load_diagnostics.begin(), omission_services.value().load_diagnostics.end(),
                [&](const auto& note) {
                    return note.code == "campaign_omitted_faction_tag" && note.severity == eawr::core::Severity::warning
                        && note.message.find(source->starting_active_player + ": Benefits_From_Corruption") != std::string::npos
                        && note.message.find("false constructor default (WGS-94)") != std::string::npos;
                }) == 1, "WGS-94 omitted faction benefit emits one load note naming the default");
            auto omission_root = cp::CampaignRoot::create(omission_plan.value(), omission_services.value());
            if (!omission_root) throw std::runtime_error(eawr::core::format_diagnostic(omission_root.error()));
            const auto& movement_players = omission_root.value().game()->galaxy().setup().movement->players;
            expect(std::any_of(movement_players.begin(), movement_players.end(), [&](const auto& player) {
                return player.player == *options.solo_reference_human && !player.benefits_from_corruption;
            }), "WGS-94 the live campaign uses false for an omitted faction benefit");
            auto malformed = data;
            malformed.issues.push_back({eawr::data::galactic::IssueKind::bad_value, {}, 0,
                source->starting_active_player, "Benefits_From_Corruption", "unknown", "invalid Boolean"});
            expect(!cp::prepare_live_campaign_services(filesystem, catalog.catalog, malformed, types,
                planned.value(), "Normal_Default"), "malformed faction authoring cannot become a fresh default");
            auto nonplayable_options = options;
            const auto pirates = std::find_if(options.players.begin(), options.players.end(),
                [](const auto& player) { return player.faction == "Pirates"; });
            expect(pirates != options.players.end(), "stock non-playable Pirates binding exists");
            if (pirates != options.players.end()) {
                std::erase_if(nonplayable_options.seats, [&](const auto& seat) { return seat.player == pirates->player.player_id; });
                nonplayable_options.seats.push_back({gc::SeatId{99}, pirates->player.player_id, gc::SeatKind::human, 99, true, 99});
                auto rejected = eawr::platform::PreparedLiveCampaign::create(filesystem_owner, catalog.catalog,
                    data, types, name, nonplayable_options, "Normal_Default");
                expect(!rejected && rejected.error().message.find("playable faction") != std::string::npos,
                    "active human Pirates seat refuses explicitly before live startup");
            }
            auto protected_data = data;
            const auto selected = std::find_if(protected_data.campaigns.begin(), protected_data.campaigns.end(),
                [&](const auto& row) { return row.name == source->name; });
            selected->starting_forces.push_back({"Empire", source->planets.front(), "Grand_Moff_Tarkin_Team"});
            auto protected_plan = cp::plan_live_campaign_setup(filesystem, protected_data, types, name, options, "Normal_Default");
            if (!protected_plan) throw std::runtime_error(eawr::core::format_diagnostic(protected_plan.error()));
            auto protection = cp::prepare_live_campaign_services(filesystem, catalog.catalog, protected_data,
                types, protected_plan.value(), "Normal_Default");
            expect(static_cast<bool>(protection), "authored Tarkin source prepares with live political abilities");
            auto economic_data = data;
            const auto economic_campaign = std::find_if(economic_data.campaigns.begin(), economic_data.campaigns.end(),
                [&](const auto& row) { return row.name == source->name; });
            const auto rebel_ground = std::find_if(source->starting_forces.begin(), source->starting_forces.end(),
                [&](const auto& row) {
                    const auto* original = types.find(row.type);
                    return row.faction == "Rebel" && original && std::find(original->behavior.begin(), original->behavior.end(),
                        "DUMMY_GROUND_COMPANY") != original->behavior.end();
                });
            expect(rebel_ground != source->starting_forces.end(), "stock Rebel surface force provides a compatible test location");
            if (rebel_ground == source->starting_forces.end()) throw std::runtime_error("missing Rebel ground starting force");
            economic_campaign->starting_forces.push_back({"Rebel", rebel_ground->location, "Mon_Mothma_Team"});
            auto economic_plan = cp::plan_live_campaign_setup(filesystem, economic_data, types, name, options, "Normal_Default");
            if (!economic_plan) throw std::runtime_error(eawr::core::format_diagnostic(economic_plan.error()));
            auto economic_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, economic_data,
                types, economic_plan.value(), "Normal_Default");
            if (!economic_services) throw std::runtime_error(eawr::core::format_diagnostic(economic_services.error()));
            auto economic_root = cp::CampaignRoot::create(economic_plan.value(), economic_services.value());
            if (!economic_root) throw std::runtime_error(eawr::core::format_diagnostic(economic_root.error()));
            const auto mothma = std::find_if(options.types.begin(), options.types.end(),
                [](const auto& row) { return row.original_type == "Mon_Mothma"; });
            expect(mothma != options.types.end(), "stock Mon Mothma original binds");
            if (mothma == options.types.end()) throw std::runtime_error("stock Mon Mothma binding missing");
            const auto& nested_income = *economic_root.value().game()->galaxy().setup().income;
            expect(std::any_of(nested_income.sources.begin(), nested_income.sources.end(),
                [&](const auto& row) { return row.type == mothma->id; }),
                "nested Mon Mothma economic actor binds without refusing campaign startup");

            // Stock data supplies both discounts; only the test's starting roster changes.
            auto price_data = data;
            const auto price_campaign = std::find_if(price_data.campaigns.begin(), price_data.campaigns.end(),
                [&](const auto& row) { return row.name == source->name; });
            price_campaign->starting_forces.push_back({"Empire", "Coruscant", "Emperor_Palpatine_Team"});
            auto price_options = options;
            const auto empire = std::find_if(options.players.begin(), options.players.end(),
                [](const auto& row) { return row.faction == "Empire"; });
            if (empire == options.players.end()) throw std::runtime_error("stock Empire player missing");
            price_options.solo_reference_human = empire->player.player_id;
            for (auto& seat : price_options.seats) {
                seat.kind = seat.player == *price_options.solo_reference_human ? gc::SeatKind::human : gc::SeatKind::ai;
                seat.human_side_id = seat.kind == gc::SeatKind::human ? seat.player : 0;
            }
            auto price_plan = cp::plan_live_campaign_setup(filesystem, price_data, types, name, price_options, "Normal_Default");
            if (!price_plan) throw std::runtime_error(eawr::core::format_diagnostic(price_plan.error()));
            auto price_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, price_data,
                types, price_plan.value(), "Normal_Default");
            if (!price_services) throw std::runtime_error(eawr::core::format_diagnostic(price_services.error()));
            auto price_root = cp::CampaignRoot::create(price_plan.value(), price_services.value());
            if (!price_root) throw std::runtime_error(eawr::core::format_diagnostic(price_root.error()));
            const auto coruscant = std::find_if(price_plan.value().locations().begin(), price_plan.value().locations().end(),
                [](const auto& row) { return row.original_type == "Coruscant"; });
            const auto tartan = std::find_if(options.types.begin(), options.types.end(),
                [](const auto& row) { return row.original_type == "Tartan_Patrol_Cruiser"; });
            if (coruscant == price_plan.value().locations().end() || !coruscant->planet || tartan == options.types.end())
                throw std::runtime_error("stock Coruscant/Tartan binding missing");
            auto price_session = gc::GalacticSession::create(price_root.value().game()->galaxy().setup());
            if (!price_session) throw std::runtime_error(eawr::core::format_diagnostic(price_session.error()));
            auto price_galaxy = std::move(price_session).value();
            const auto price = [&] {
                const auto snapshot = price_galaxy.snapshot();
                const auto rows = snapshot->production_offers();
                const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) {
                    return value.planet == coruscant->planet->id && value.type == tartan->id;
                });
                if (row == rows.end() || !row->price) throw std::runtime_error("stock Tartan price unavailable");
                return row->price->trunc_to_integer();
            };
            expect(price() == 688, "Coruscant Tartan price includes Sullust and the nested Emperor: 688");
            const auto emperor_type = std::find_if(options.types.begin(), options.types.end(),
                [](const auto& row) { return row.original_type == "Emperor_Palpatine"; });
            if (emperor_type == options.types.end()) throw std::runtime_error("stock Emperor type missing");
            const auto actors = price_root.value().game()->galaxy().snapshot()->actor_records();
            const auto emperor = std::find_if(actors.begin(), actors.end(),
                [&](const auto& actor) { return actor.original_type == emperor_type->id; });
            if (emperor == actors.end()) throw std::runtime_error("nested Emperor actor missing");
            const std::vector<eawr::sim::EntityId> losses{emperor->id};
            auto removed = price_galaxy.apply_battle_losses(losses);
            if (!removed) throw std::runtime_error(eawr::core::format_diagnostic(removed.error()));
            expect(price() == 1000, "without the Emperor Coruscant keeps only Sullust's discount: 1000");
        }
        auto services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, types, planned.value(), "Normal_Default");
        if (!services) throw std::runtime_error(eawr::core::format_diagnostic(services.error()));
        gc::GalacticSetup missing_movement;
        missing_movement.census.emplace(); missing_movement.production.emplace();
        auto refused_income = services.value().income(planned.value(), missing_movement);
        expect(!refused_income && refused_income.error().message.find("movement contents") != std::string::npos,
            "income binding requires movement inputs rather than silently ignoring nested sources");
        auto created = cp::CampaignRoot::create(planned.value(), services.value());
        if (!created) throw std::runtime_error(eawr::core::format_diagnostic(created.error()));
        auto campaign = std::move(created).value(); const auto& setup = campaign.game()->galaxy().setup();
        if (name == "Sandbox_Equal_Footing_Empire" && !slots_only && !domains_only && protection_case.empty())
            stock_console_orders(planned.value(), services.value(), options);
        if (name == "Sandbox_Equal_Footing_Empire") {
            const auto probe = std::find_if(options.types.begin(), options.types.end(),
                [](const auto& row) { return row.original_type == "Generic_Probe_Droid"; });
            expect(probe != options.types.end() && setup.ability_host.has_value(),
                "installed XML probe reaches the live ability-host provider");
            if (probe == options.types.end() || !setup.ability_host)
                throw std::runtime_error("installed probe ability host missing");
            const auto& host = *setup.ability_host;
            const auto profile = std::find_if(host.profiles.begin(), host.profiles.end(),
                [&](const auto& row) { return row.type == probe->id; });
            expect(profile != host.profiles.end() && profile->spy.has_value(),
                "unit System_Spy_Ability survives XML economic loading into the live profile");
            if (profile == host.profiles.end() || !profile->spy)
                throw std::runtime_error("installed probe spy profile missing");
            expect(profile->spy->name == "PROBE_DROID_SYSTEM_SPY" && profile->spy->initially_enabled
                && profile->spy->causes_despawn && profile->spy->duration == eawr::sim::math::Fixed::from_integer(60).value()
                && std::find(profile->ground_activated.begin(), profile->ground_activated.end(), gc::AbilityKind::system_spy)
                    != profile->ground_activated.end()
                && std::find(host.activated_spy_abilities.begin(), host.activated_spy_abilities.end(), profile->spy->name)
                    != host.activated_spy_abilities.end(),
                "installed probe has its enabled consuming 60-second Ground_Activated spy and authored route");
            // WGCH-39/40/206: the stock smuggler's Siphon_Credits_Ability binds through the authored activated-name list.
            const auto smuggler = std::find_if(host.profiles.begin(), host.profiles.end(), [](const auto& row) { return row.siphon.has_value(); });
            expect(smuggler != host.profiles.end(), "an installed siphon bearer reaches the live ability host");
            // WGCH-20/52: a siphon is a target without a cost too, so every bearer keeps a permission row.
            for (const auto& row : host.profiles) if (row.siphon)
                expect(std::any_of(host.neutralization_targets.begin(), host.neutralization_targets.end(),
                    [&](const auto& target) { return target.type == row.type; }), "a siphon bearer has its neutralization permissions");
            // WGCH-52: the generic mark is kept for every bound type, with or without an ability profile.
            for (const auto& row : options.types) {
                const auto* type = types.find(row.original_type);
                if (type) expect(std::binary_search(host.generic_hero_types.begin(), host.generic_hero_types.end(), row.id)
                    == type->generic_hero.value_or(false), "the ability host lists exactly the generic heroes");
            }
            if (smuggler != host.profiles.end()) {
                const auto half = eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale / 2);
                expect(smuggler->siphon->minimum == half && smuggler->siphon->maximum == half && smuggler->siphon->cycles == 5
                    && smuggler->siphon->initially_enabled && smuggler->siphon->causes_despawn
                    && std::find(smuggler->ground_activated.begin(), smuggler->ground_activated.end(), gc::AbilityKind::credit_siphon)
                        != smuggler->ground_activated.end()
                    && std::find(host.activated_siphon_abilities.begin(), host.activated_siphon_abilities.end(), smuggler->siphon->name)
                        != host.activated_siphon_abilities.end(),
                    "the stock smuggler siphons half for five cycles, consumes itself and is routed by the authored name list");
                // WGM-83/102: the stock smuggler does not author the no-ability flag, so it keeps its plain move everywhere.
                bool travels_freely = false;
                if (setup.fleet_control) for (const auto& row : setup.fleet_control->types)
                    if (row.type == smuggler->type) travels_freely = row.can_hyperspace_without_ability;
                expect(travels_freely, "the stock smuggler still travels freely (it is not ability-bound)");
            }
        }
        if (name == "Sandbox_Equal_Footing_Underworld") {
            // CGS-21: a synthetic costless original has no force, roster or
            // purchase route, but a planet's category time effect still selects it.
            const auto economics = eawr::units::galactic_economic_table(catalog.catalog);
            std::optional<gc::TypeId> source_id;
            std::vector<std::string> categories;
            for (const auto& profile : economics.types) {
                if (profile.object_class != "Planet") continue;
                const auto location = std::find_if(planned.value().locations().begin(), planned.value().locations().end(),
                    [&](const auto& row) { return row.original_type == profile.name && row.planet.has_value(); });
                if (location == planned.value().locations().end()) continue;
                for (const auto& ability : profile.reductions) {
                    if (ability.price || ability.included_categories.empty() || !ability.excluded_categories.empty()) continue;
                    categories = ability.included_categories;
                    const auto source_actor = std::find_if(setup.census->objects.begin(), setup.census->objects.end(),
                        [&](const auto& row) { return row.id == location->planet->id; });
                    if (source_actor != setup.census->objects.end()) source_id = source_actor->original_type;
                    break;
                }
                if (source_id) break;
            }
            expect(source_id.has_value(), "installed campaign supplies a category time-reduction planet");
            if (!source_id) throw std::runtime_error("category time-reduction source missing");
            auto modded = types; auto modded_options = options;
            eawr::units::GalacticType extra; extra.name = "Synthetic_Costless_Target";
            extra.object_class = "SpaceUnit"; extra.category_mask = categories;
            const auto extra_id = modded_options.types.back().id + 1;
            modded.types.push_back(extra); modded_options.types.push_back({extra_id, extra.name});
            const auto modded_plan = cp::plan_live_campaign_setup(filesystem, data, modded, name, modded_options, "Normal_Default").value();
            const auto modded_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, modded,
                modded_plan, "Normal_Default").value();
            const auto modded_root = cp::CampaignRoot::create(modded_plan, modded_services).value();
            const auto& modded_setup = modded_root.game()->galaxy().setup();
            expect(std::any_of(modded_setup.income->types.begin(), modded_setup.income->types.end(),
                [&](const auto& profile) { return std::any_of(profile.reductions.begin(), profile.reductions.end(),
                    [&](const auto& row) { return row.type == extra_id && !row.price; }); }),
                "CGS-21 live selection keeps a costless original outside the creation table");
            expect(std::none_of(modded_setup.census->objects.begin(), modded_setup.census->objects.end(),
                [&](const auto& row) { return row.original_type == extra_id; }), "economic target selection creates no object");
        }
        // WGEP-73/74: installed nonplanet source profiles retain separate player
        // selectors even when no source of that original type starts on the map.
        for (const auto& profile : setup.income->types) {
            const auto* original = planned.value().original_type(profile.type);
            if (!original || original->object_class == "Planet") continue;
            for (const auto& row : profile.reductions)
                expect(row.source_owner.has_value(), "nonplanet reduction targets are qualified by source owner at campaign startup");
        }
        // Story-only leaders (no starting object) still carry their authored price reductions: the plot places them later.
        for (const auto* leader : {"Emperor_Palpatine", "Mon_Mothma"}) {
            const auto original = std::find_if(options.types.begin(), options.types.end(),
                [&](const auto& row) { return row.original_type == leader; });
            expect(original != options.types.end(), std::string(leader) + " binds in the stock campaign");
            if (original == options.types.end()) continue;
            const auto profile = std::find_if(setup.income->types.begin(), setup.income->types.end(),
                [&](const auto& row) { return row.type == original->id; });
            expect(profile != setup.income->types.end() && !profile->reductions.empty(),
                std::string(leader) + " keeps its price reductions although no stock start object holds it");
        }
        if (slots_only) {
            const auto ui = eawr::data::ui::load_command_bar(filesystem).value();
            for (const auto shell_name : {"i_main_commandbar", "i_main_organize"}) {
                const auto* component = ui.catalog.find(shell_name);
                if (!component) throw std::runtime_error("stock galactic shell missing");
                const auto anchors = eawr::data::ui::load_shell_anchors(filesystem,
                    component->text(eawr::data::ui::Field::model_name)).value();
                expect(!anchors.shell.find("Text_Planetary_Pop"), "stock galactic shells do not author a numeric structure counter");
                if (std::string_view(shell_name) == "i_main_organize")
                    expect(anchors.shell.find("Planet_structure_00") && anchors.shell.find("Planet_structure_08"),
                        "stock focused shell authors the structure icon slots");
                else expect(anchors.shell.find("Text_Day_Counter"), "the numeric fiscal cycle belongs to the galactic command bar");
            }
            structure_slot_counter(std::move(campaign), planned.value(), options); return;
        }
        const auto* bothawui = data.planet("Bothawui");
        expect(bothawui && bothawui->system_spies.size() == 1
            && bothawui->system_spies[0].mask == 61438U
            && bothawui->system_spies[0].influence_range == eawr::sim::math::Fixed::from_raw(150 * eawr::sim::math::Fixed::scale),
            "installed Bothawui authored spy flags and range load");
        const auto network = std::find_if(setup.observer->planet_spies.begin(), setup.observer->planet_spies.end(),
            [](const auto& row) { return row.text_identity == "Bothawui"; });
        expect(network != setup.observer->planet_spies.end(), "installed live campaign registers Bothawui network without a runtime name special case");
        if (network != setup.observer->planet_spies.end()) {
            const auto origin = std::find_if(setup.planets.begin(), setup.planets.end(), [&](const auto& row) { return row.id == network->planet; });
            std::size_t targets{};
            for (const auto& record : setup.observer->records) for (const auto& effect : record.sources)
                if (effect.source == network->planet && effect.ability == network->ability) {
                    expect(record.player == origin->owner && effect.mask == 61438U
                        && effect.final_frame == std::numeric_limits<std::uint64_t>::max(), "installed automatic network applies authored permanent intelligence for its live owner");
                    ++targets;
                }
            expect(targets > 1, "installed Bothawui network influences nearby campaign planets");
        }
        expect(setup.control && setup.production && setup.census && setup.income && setup.observer, "stock root installs complete services");
        if (domains_only) { production_domains(setup, planned.value()); return; }
        // WGEP-158..162: positive cost never admits alone. The oracle below recomputes the authored
        // predicates from the type table, independently of the setup path.
        const auto has_behavior = [](const eawr::units::GalacticType& type, const char* behavior) {
            return std::find(type.behavior.begin(), type.behavior.end(), behavior) != type.behavior.end();
        };
        const auto authored_gate = [&](const eawr::units::GalacticType& type) {
            const bool cost = type.build_cost_credits && type.build_cost_credits->raw() >= eawr::sim::math::Fixed::scale;
            return cost && (type.required_ground_base_level.value_or(0) != 0 || has_behavior(type, "DUMMY_GROUND_STRUCTURE")
                || type.required_star_base_level.value_or(0) != 0
                || (has_behavior(type, "DUMMY_STAR_BASE") && type.base_level.value_or(0) == 1));
        };
        std::set<std::string> member_names;
        for (const auto& type : types.types) {
            member_names.insert(type.company_units.begin(), type.company_units.end());
            member_names.insert(type.squadron_units.begin(), type.squadron_units.end());
        }
        // The shape the other content gates would admit for direct production, so only the new gate decides.
        const auto direct_shape = [&](const eawr::units::GalacticType& type) {
            const bool role = has_behavior(type, "DUMMY_STAR_BASE") || has_behavior(type, "DUMMY_GROUND_STRUCTURE")
                || has_behavior(type, "DUMMY_ORBITAL_STRUCTURE") || has_behavior(type, "DUMMY_STARSHIP")
                || has_behavior(type, "DUMMY_GROUND_COMPANY") || has_behavior(type, "DUMMY_SPACE_FIGHTER_SQUADRON")
                || type.build_advances_tech_level.value_or(0) > 0;
            return role && !has_behavior(type, "DUMMY_GROUND_BASE") && !has_behavior(type, "TRANSPORT")
                && type.required_planets.empty() && !member_names.contains(type.name);
        };
        const auto offer_of = [&](const gc::GalacticSetup& built, gc::TypeId id) -> const gc::ProductionOffer* {
            for (const auto& location : built.production->planets)
                for (const auto& row : location.offers) if (row.type == id) return &row;
            return nullptr;
        };
        std::set<std::string> refused_stock;
        std::size_t kept_stock = 0, orbital_offers = 0;
        for (const auto& location : setup.production->planets) for (const auto& row : location.offers) {
            const auto* original = planned.value().original_type(row.type);
            if (!original) continue;
            // RGC-01/02: the orbital token selects structure admission; authored gates still apply.
            if (has_behavior(*original, "DUMMY_ORBITAL_STRUCTURE")) {
                ++orbital_offers;
                expect(row.kind == gc::ProductionKind::structure && row.domain == gc::ProductionDomain::space,
                    "orbital production offers use space-special structure slot accounting");
            }
            const bool gate = authored_gate(*original);
            if (!gate) expect(!row.direct_build_allowed, "a type without level or role is never directly buildable");
            // Unpriced types are refused by the price gate regardless; only priced types are attributable here.
            const bool priced = original->build_cost_credits && original->build_cost_credits->raw() >= eawr::sim::math::Fixed::scale;
            if (!priced || !direct_shape(*original)) continue;
            expect(row.direct_build_allowed == gate, "directly buildable shape follows the authored construction predicates");
            if (row.direct_build_allowed) ++kept_stock; else refused_stock.insert(original->name);
        }
        expect(orbital_offers > 0, "stock production regression exercises authored orbital offers");
        // Stock heroes and their dummy variants author a cost but no level and no role.
        // Fin_Home_One is the cinematic-only variant of Home_One; the cinematic gate already refused it.
        expect(refused_stock == std::set<std::string>{"Fin_Home_One", "Home_One", "Millennium_Falcon_Ground",
            "Millennium_Falcon_Space", "Red_Squadron", "Sundered_Heart", "Sundered_Heart_Cinematic_Clone"},
            "stock construction gate refuses only the zero-level hero ships and their variants");
        expect(kept_stock > 0, "stock construction gate keeps ordinary ships, companies, structures and starbases");
        std::cout << "construction gate campaign=" << name << " refused=" << refused_stock.size()
            << " kept_direct_offers=" << kept_stock << '\n';
        for (const auto& refused : refused_stock) std::cout << "  refused " << refused << '\n';
        const auto ordinary = std::find_if(types.types.begin(), types.types.end(), [&](const auto& type) {
            return has_behavior(type, "DUMMY_STARSHIP") && direct_shape(type)
                && !type.named_hero.value_or(false) && type.required_star_base_level.value_or(0) != 0
                && type.build_cost_credits && type.build_cost_credits->raw() >= eawr::sim::math::Fixed::scale
                && std::find(type.affiliation.begin(), type.affiliation.end(), source->starting_active_player) != type.affiliation.end();
        });
        const auto hero_binding = std::find_if(options.types.begin(), options.types.end(),
            [](const auto& row) { return row.original_type == "Home_One"; });
        const auto ordinary_binding = ordinary == types.types.end() ? options.types.end() : std::find_if(options.types.begin(), options.types.end(),
            [&](const auto& row) { return row.original_type == ordinary->name; });
        const auto published_admission = [&](const gc::GalacticSnapshot& snapshot, gc::TypeId id) {
            std::optional<gc::ProductionAdmission> result;
            for (const auto& row : snapshot.production_offers()) {
                if (row.type != id || row.player != *options.solo_reference_human) continue;
                if (!result || *result == gc::ProductionAdmission::unavailable) result = row.admission;
            }
            return result;
        };
        if (source->name == "Sandbox_Equal_Footing_Rebel") {
            expect(hero_binding != options.types.end() && ordinary_binding != options.types.end(),
                "stock Rebel hero ship and ordinary ship bind for the mod-shaped gate controls");
            if (hero_binding == options.types.end() || ordinary_binding == options.types.end())
                throw std::runtime_error("stock gate controls unbound");
            const auto stock_hero = published_admission(*campaign.game()->galaxy().snapshot(), hero_binding->id);
            expect(stock_hero && *stock_hero == gc::ProductionAdmission::unavailable,
                "stock hero ship is unavailable in the published production list");
            const auto stock_ordinary = published_admission(*campaign.game()->galaxy().snapshot(), ordinary_binding->id);
            expect(stock_ordinary && *stock_ordinary != gc::ProductionAdmission::unavailable,
                "stock ordinary ship passes the content gates in the published production list");
            // Mod-shaped authoring: a hero gains a starbase level (buildable), while an ordinary ship keeps its
            // positive cost but loses both levels (refused). No name list is involved in either direction.
            auto modded = types;
            for (auto& type : modded.types) {
                if (type.name == "Home_One") type.required_star_base_level = 1;
                if (type.name == ordinary->name) { type.required_star_base_level = 0; type.required_ground_base_level = 0; }
            }
            auto modded_plan = cp::plan_live_campaign_setup(filesystem, data, modded, name, options, "Normal_Default");
            if (!modded_plan) throw std::runtime_error(eawr::core::format_diagnostic(modded_plan.error()));
            auto modded_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, modded,
                modded_plan.value(), "Normal_Default");
            if (!modded_services) throw std::runtime_error(eawr::core::format_diagnostic(modded_services.error()));
            auto modded_root = cp::CampaignRoot::create(modded_plan.value(), modded_services.value());
            if (!modded_root) throw std::runtime_error(eawr::core::format_diagnostic(modded_root.error()));
            auto modded_campaign = std::move(modded_root).value();
            const auto& modded_setup = modded_campaign.game()->galaxy().setup();
            const auto* modded_hero = offer_of(modded_setup, hero_binding->id);
            const auto* modded_ordinary = offer_of(modded_setup, ordinary_binding->id);
            expect(modded_hero && modded_hero->direct_build_allowed && modded_hero->price.raw() > 0,
                "mod-authored starbase level makes a named hero directly buildable");
            expect(modded_ordinary && !modded_ordinary->direct_build_allowed && modded_ordinary->price.raw() > 0,
                "positive cost with zero levels and no role stays refused");
            const auto modded_snapshot = modded_campaign.game()->galaxy().snapshot();
            const auto hero_row = published_admission(*modded_snapshot, hero_binding->id);
            expect(hero_row && *hero_row != gc::ProductionAdmission::unavailable,
                "mod-authored hero reaches the later production gates in the published list");
            const auto ordinary_row = published_admission(*modded_snapshot, ordinary_binding->id);
            expect(ordinary_row && *ordinary_row == gc::ProductionAdmission::unavailable,
                "zero-level positive-cost ship is unavailable in the published production list");
        }
        expect(!setup.fleets.empty() && !setup.movement->contents.empty(), "stock nested forces retain live identities");
        // These authored Equal Footing rosters have no named stealth hero.
        // Exercise the actual installed hero constructor, including its real
        // transport/payload and automatic ability initialization, before save.
        // Keep the original root at tick zero for the startup ownership transfer.
        auto hero_data = data;
        std::optional<cp::CampaignRoot> hero_campaign;
        eawr::checkpoint::GameLoadOptions load_options;
        eawr::sim::EntityId hero_birth_frontier{};
        if (source->name == "Sandbox_Equal_Footing_Underworld") {
            const auto hero = std::find_if(options.types.begin(), options.types.end(),
                [](const auto& row) { return row.original_type == "Boba_Fett_Team"; });
            const auto owner = std::find_if(options.players.begin(), options.players.end(),
                [](const auto& row) { return row.faction == "Empire"; });
            expect(hero != options.types.end() && owner != options.players.end(), "installed Boba Fett constructor and faction bind");
            if (hero == options.types.end() || owner == options.players.end()) throw std::runtime_error("stock stealth hero fixture unbound");
            const auto planet = std::find_if(setup.planets.begin(), setup.planets.end(),
                [&](const auto& row) { return row.owner == owner->player.player_id; });
            if (planet == setup.planets.end()) throw std::runtime_error("stock stealth hero has no owned construction site");
            const auto location = std::find_if(planned.value().locations().begin(), planned.value().locations().end(),
                [&](const auto& row) { return row.planet && row.planet->id == planet->id; });
            if (location == planned.value().locations().end()) throw std::runtime_error("stock stealth hero site has no authored location");
            // Reachability comes from the authored roster, through the same
            // stock plan/services path as production; catalog-wide IDs alone
            // cannot qualify an unbuildable hero or its nested dependencies.
            const auto hero_source = std::find_if(hero_data.campaigns.begin(), hero_data.campaigns.end(),
                [&](const auto& row) { return row.name == source->name; });
            if (hero_source == hero_data.campaigns.end()) throw std::runtime_error("stock stealth hero campaign is absent");
            hero_source->starting_forces.push_back({owner->faction, location->original_type, hero->original_type});
            // Equal Footing does not place the droid team at tick zero. Qualify
            // its real transport/payload through the same authored roster path.
            const auto droid_site = std::find_if(source->starting_forces.begin(), source->starting_forces.end(),
                [](const auto& force) { return force.faction == "Rebel"; });
            expect(droid_site != source->starting_forces.end(), "stock droid fixture has an authored Rebel site");
            if (droid_site == source->starting_forces.end()) throw std::runtime_error("stock droid fixture site missing");
            hero_source->starting_forces.push_back({droid_site->faction, droid_site->location, "Droids_Team"});
            auto hero_plan = cp::plan_live_campaign_setup(filesystem, hero_data, types, name, options, "Normal_Default");
            if (!hero_plan) throw std::runtime_error(eawr::core::format_diagnostic(hero_plan.error()));
            auto hero_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, hero_data,
                types, hero_plan.value(), "Normal_Default");
            if (!hero_services) throw std::runtime_error(eawr::core::format_diagnostic(hero_services.error()));
            expect(std::any_of(hero_services.value().stock_starting_forces->bindings.begin(),
                hero_services.value().stock_starting_forces->bindings.end(),
                [&](const auto& row) { return row.id == hero->id && row.original_type == hero->original_type; }),
                "authored hero fixture qualifies its original through the stock constructor binding graph");
            auto hero_created = cp::CampaignRoot::create(std::move(hero_plan).value(), hero_services.value());
            if (!hero_created) throw std::runtime_error(eawr::core::format_diagnostic(hero_created.error()));
            hero_campaign.emplace(std::move(hero_created).value());
            auto& hero_game = *hero_campaign->game();
            // Named failure seam: retain the stock constructor tree but remove
            // its qualified combat dispatch, so the live aggregate must refuse.
            for (const auto workers : eawr::platform::determinism_worker_counts()) {
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                auto unqualified_setup = hero_game.galaxy().setup();
                for (auto& type : unqualified_setup.production->nested_creation->types)
                    type.combat_role = gc::ActorCombatRole::unavailable;
                auto unqualified = gc::GalacticSession::create(unqualified_setup);
                if (!unqualified) throw std::runtime_error(eawr::core::format_diagnostic(unqualified.error()));
                const gc::GalacticSession::NativeProductionRequest request{owner->player.player_id, planet->id, hero->id, {}};
                const auto stock = cp::stock_native_force_builder(hero_services.value().stock_starting_forces, request);
                const auto rejected = unqualified.value().place_due_hero(request,
                    [stock](const auto& snapshot, auto frontier) {
                        auto placement = stock(snapshot, frontier);
                        if (placement) for (auto& actor : placement.value().originals)
                            actor.combat_role = gc::ActorCombatRole::unavailable;
                        return placement;
                    }, executor);
                expect(!rejected && rejected.error().code == gc::diagnostic_codes::invalid_setup,
                    "unqualified constructed fleet refuses the actual predicate instead of storing original-type defaults");
                expect(!unqualified.value().step(executor), "failed constructor cannot resume its partial mutation");
            }
            hero_birth_frontier = hero_game.galaxy().next_entity_id();
            cp::TacticalReturnState due;
            due.heroes.push_back({hero_birth_frontier, hero->id, 0,
                owner->player.player_id, owner->player.player_id, planet->id, 1});
            // This synthetic deadline is fixture setup, not a recorded command.
            // Reinstall the same initial record and real placement adapter before
            // checkpoint resimulation so it reconstructs the same actor birth.
            load_options.configure_session = [inputs = hero_services.value().stock_starting_forces,
                due_bytes = cp::encode_tactical_return_state(due)](cp::GameSession& game) {
                auto bound = cp::bind_stock_hero_returns(game, inputs);
                if (!bound) return bound;
                return game.restore_return_state(due_bytes);
            };
            auto scheduled = load_options.configure_session(hero_game);
            if (!scheduled) throw std::runtime_error(eawr::core::format_diagnostic(scheduled.error()));
            const eawr::platform::ThreadWorkerAdapter executor(1);
            const auto stepped = hero_game.step(executor);
            if (!stepped) throw std::runtime_error(eawr::core::format_diagnostic(stepped.error()));
            // GFS-10/GFC-25: the first scheduled-creation pass reads frame zero;
            // GFD-04 advances the timer only after the frame's services finish.
            expect(hero_game.return_state().heroes.size() == 1 && hero_game.galaxy().clock().galactic_frame == 1,
                "installed deadline-one hero remains pending after the frame-zero pass");
            const auto due_step = hero_game.step(executor);
            if (!due_step) throw std::runtime_error(eawr::core::format_diagnostic(due_step.error()));
            expect(hero_game.return_state().heroes.empty(), "installed stock constructor completes the explicit due hero fixture");
            // #10031 placement matrix: every named hero the installed data can respawn (hero company, hero squadron, named ship) must
            // be created by the stock due-placement path, with a primary result, at an owned planet. A null primary keeps a due record
            // forever and blocks the hero's next respawn; a failure stops the session. Each type runs on its own copy of the live
            // galaxy, so one failure never hides the next.
            {
                const eawr::platform::ThreadWorkerAdapter matrix_executor(1);
                std::size_t tried = 0;
                for (const auto& row : options.types) {
                    const auto* named = types.find(row.original_type);
                    if (!named || !named->named_hero.value_or(false)) continue;
                    const auto behaves = [&](const char* name) {
                        return std::find(named->behavior.begin(), named->behavior.end(), name) != named->behavior.end();
                    };
                    if (!(behaves("DUMMY_GROUND_COMPANY") || behaves("DUMMY_SPACE_FIGHTER_SQUADRON") || behaves("DUMMY_STARSHIP"))) continue;
                    // A type outside the stock constructor's binding graph is not reachable from this fixture's roster (a hero the
                    // campaign never creates is never defeated, so never respawned); a transport ship is never a respawn type itself.
                    const auto& graph = hero_services.value().stock_starting_forces->bindings;
                    if (std::none_of(graph.begin(), graph.end(), [&](const auto& bound) { return bound.id == row.id; })) {
                        std::cout << "hero placement matrix: " << row.original_type << " not in this fixture's binding graph" << char(10);
                        continue;
                    }
                    if (behaves("TRANSPORT") && behaves("DUMMY_STARSHIP")) continue;
                    auto fresh = gc::GalacticSession::create(hero_game.galaxy().setup());
                    if (!fresh) throw std::runtime_error(eawr::core::format_diagnostic(fresh.error()));
                    const gc::GalacticSession::NativeProductionRequest request{owner->player.player_id, planet->id, row.id, {}};
                    const auto before = fresh.value().snapshot()->fleets().size() + fresh.value().snapshot()->control()->planets[0].landed.size();
                    const auto placed = fresh.value().place_due_hero(request,
                        cp::stock_native_force_builder(hero_services.value().stock_starting_forces, request), matrix_executor);
                    ++tried;
                    const auto after = fresh.value().snapshot()->fleets().size() + fresh.value().snapshot()->control()->planets[0].landed.size();
                    std::cout << "hero placement matrix: " << row.original_type << (placed ? (placed.value().primary ? " placed" : " NULL-PRIMARY")
                        : " FAILED " + placed.error().message) << " objects+" << (after - before) << '\n';
                    expect(placed && placed.value().primary != 0, "hero placement matrix: " + row.original_type + " gets a primary placement");
                }
                expect(tried > 0, "hero placement matrix covers the installed named heroes");
            }
        }
        const auto& checkpoint_game = hero_campaign ? *hero_campaign->game() : *campaign.game();
        const auto born = checkpoint_game.galaxy().snapshot();
        bool stock_stealth_hero_fleet = false;
        std::vector<gc::FleetId> stealth_hero_fleets;
        for (const auto& fleet : born->fleets()) {
            const auto skip = born->fleet_combat_skip(fleet.id);
            if (!skip) throw std::runtime_error("installed fleet " + std::to_string(fleet.id) + ": "
                + eawr::core::format_diagnostic(skip.error()));
            if (hero_campaign && fleet.id >= hero_birth_frontier) {
                const auto& blockers = *born->production()->fleet_blockers;
                const auto blocker = std::find_if(blockers.begin(), blockers.end(),
                    [&](const auto& row) { return row.fleet == fleet.id; });
                expect(blocker != blockers.end() && blocker->skips_space_combat == skip.value(),
                    "due hero constructor blocker matches its actual recursive combat-skip predicate before saving");
            }
            if (!skip || !skip.value()) continue;
            for (const auto& actor : born->actor_records()) {
                // The roster hero qualifies the graph; only the later due birth
                // may satisfy this constructor/aggregate-stealth proof.
                if (actor.id < hero_birth_frontier) continue;
                const auto binding = std::find_if(options.types.begin(), options.types.end(),
                    [&](const auto& row) { return row.id == actor.current_type; });
                const auto* authored = binding == options.types.end() ? nullptr : types.find(binding->original_type);
                auto parent = actor.container;
                for (unsigned depth = 0; parent && parent != fleet.id && depth < 32; ++depth) {
                    const auto records = born->actor_records();
                    const auto at = std::find_if(records.begin(), records.end(), [&](const auto& row) { return row.id == parent; });
                    parent = at == records.end() ? 0 : at->container;
                }
                stock_stealth_hero_fleet |= parent == fleet.id && authored && authored->named_hero.value_or(false)
                    && actor.abilities.combat_skip;
                if (parent == fleet.id && authored && authored->named_hero.value_or(false) && actor.abilities.combat_skip)
                    stealth_hero_fleets.push_back(fleet.id);
            }
        }
        installed_stealth_hero_fleet |= stock_stealth_hero_fleet;
        std::cout << "live hero fleet campaign=" << name << " stealthed=" << stock_stealth_hero_fleet << '\n';
        for (const auto& actor : born->actor_records()) {
            const auto garrison = born->actor_garrison(actor.id);
            expect(garrison && !garrison.value(), "installed ordinary GC construction retains sourced false garrison bit");
        }
        expect(setup.production->technology_types.size() == planned.value().type_bindings().size(),
            "WGEP-147 live technology registry includes every registered binding beyond the production graph");
        for (const auto& row : setup.production->technology_types) {
            const auto* registered_type = planned.value().original_type(row.type);
            expect(registered_type && row.tech == registered_type->tech_level.value_or(0), "registry retains authored internal technology");
        }
        std::size_t companies{}, squadrons{};
        for (const auto& row : born->actor_records()) {
            const auto binding = std::find_if(options.types.begin(), options.types.end(),
                [&](const auto& value) { return value.id == row.original_type; });
            if (binding == options.types.end()) continue;
            const auto* original = types.find(binding->original_type);
            if (!original) continue;
            const auto is = [&](const char* behavior) {
                return std::find(original->behavior.begin(), original->behavior.end(), behavior) != original->behavior.end();
            };
            std::string current;
            if (is("DUMMY_GROUND_COMPANY")) { current = original->company_transport; ++companies; }
            else if (is("DUMMY_SPACE_FIGHTER_SQUADRON")) { current = "Galactic_Squadron"; ++squadrons; }
            else continue;
            const auto literal = std::find_if(options.types.begin(), options.types.end(),
                [&](const auto& value) { return value.original_type == current; });
            const auto reported = born->current_type(row.id);
            expect(literal != options.types.end() && reported && reported.value() == literal->id,
                "installed fresh current representation equals the actual constructor binding");
        }
        expect(companies && squadrons, "installed fresh stock campaign proves company transport and squadron current types");
        // WGM-38/WGM-163: a company transport skips space combat exactly when every contained actor does. The expectation
        // derives from each member's authored initially enabled Galactic_Stealth_Ability, never from a unit name.
        for (const auto& row : born->actor_records()) {
            const auto binding = std::find_if(options.types.begin(), options.types.end(),
                [&](const auto& value) { return value.id == row.original_type; });
            if (binding == options.types.end()) continue;
            const auto* original = types.find(binding->original_type);
            if (!original || std::find(original->behavior.begin(), original->behavior.end(), "DUMMY_GROUND_COMPANY") == original->behavior.end()) continue;
            bool all_members_stealth = !original->company_units.empty();
            for (const auto& member : original->company_units) {
                const auto* unit = types.find(member);
                all_members_stealth = all_members_stealth && unit && std::any_of(unit->initial_stealth.begin(), unit->initial_stealth.end(),
                    [](const auto& ability) { return ability.initially_enabled.value_or(true); });
            }
            // The expectation above derives from the same type table, so pin the authored stealth members of the stock
            // Rebel droid team directly: R2-D2 and C-3PO each author an enabled Galactic_Stealth_Ability.
            std::string lowered = binding->original_type;
            std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lowered == "droids_team") {
                ++droid_teams_seen;
                for (const auto& member : original->company_units) {
                    const auto* unit = types.find(member);
                    expect(unit && !unit->initial_stealth.empty(), "stock droid team member type table carries its authored Galactic_Stealth_Ability: " + member);
                }
                expect(all_members_stealth, "stock droid team is an all-stealth company in the type table");
            }
            // Name the failing input: the transport role, the contained actors and their retained stealth scalar.
            std::size_t contained{}, contained_stealth{};
            for (const auto& member : born->actor_records()) if (member.container == row.id) {
                ++contained; contained_stealth += member.abilities.present && member.abilities.combat_skip;
            }
            expect(row.combat_role == gc::ActorCombatRole::transport, "installed company transport actor carries the transport combat role: " + binding->original_type);
            expect(contained == original->company_units.size(), "installed company transport contains every authored member actor: " + binding->original_type);
            if (all_members_stealth || lowered == "droids_team") expect(contained_stealth == contained,
                "installed company members retain their authored enabled stealth scalar: " + binding->original_type);
            const auto skip = born->actor_combat_skip(row.id);
            expect(skip && skip.value() == (all_members_stealth || lowered == "droids_team"),
                "installed company transport skips combat exactly when every contained member authors enabled stealth (WGM-38/163): " + binding->original_type);
            installed_stealth_company |= all_members_stealth && skip && skip.value();
            // The release gate prepares the same campaign with only its selected factions active (Empire, Rebel and the
            // authored human), which is the game the AI actually plays. The droid team must keep its stealth there too.
            if (lowered == "droids_team" && std::string_view(name) == "Sandbox_Equal_Footing_Underworld" && gate_droid_teams_seen == 0) {
                cp::CampaignSetupOptions gate_options = options;
                gate_options.players.clear(); gate_options.seats.clear(); gate_options.solo_reference_human.reset();
                for (const auto& faction : data.factions) {
                    const auto id = static_cast<gc::PlayerId>(gate_options.players.size() + 1);
                    const bool selected_faction = faction.name == "Empire" || faction.name == "Rebel" || faction.name == source->starting_active_player;
                    gate_options.players.push_back({{id, id, 0}, faction.name, selected_faction || !faction.is_playable.value_or(false)});
                    if (faction.name == "Empire" || faction.name == "Rebel")
                        gate_options.seats.push_back({gc::SeatId{id}, id, gc::SeatKind::ai, id - 1, true, 0});
                    if (faction.name == source->starting_active_player) {
                        gate_options.solo_reference_human = id;
                        gate_options.seats.push_back({gc::SeatId{id}, id, gc::SeatKind::human, id - 1, true, 1});
                    }
                }
                auto gate_plan = cp::plan_live_campaign_setup(filesystem, hero_data, types, name, gate_options, "Normal_Default");
                expect(bool(gate_plan), "gate-shaped installed campaign plans");
                if (gate_plan) {
                    auto gate_services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, hero_data, types, gate_plan.value(), "Normal_Default");
                    expect(bool(gate_services), "gate-shaped installed campaign services prepare");
                    if (gate_services) {
                        auto gate_root = cp::CampaignRoot::create(gate_plan.value(), gate_services.value());
                        expect(bool(gate_root), "gate-shaped installed campaign creates");
                        if (gate_root) {
                            const auto check_droids = [&](std::string_view when) {
                                const auto gate_born = gate_root.value().game()->galaxy().snapshot();
                                for (const auto& transport : gate_born->actor_records()) {
                                    const auto bound = std::find_if(gate_options.types.begin(), gate_options.types.end(),
                                        [&](const auto& value) { return value.id == transport.original_type; });
                                    if (bound == gate_options.types.end() || bound->original_type != binding->original_type) continue;
                                    if (when == "creation") ++gate_droid_teams_seen;
                                    std::size_t members{}, stealthy{};
                                    for (const auto& member : gate_born->actor_records()) if (member.container == transport.id) {
                                        ++members; stealthy += member.abilities.present && member.abilities.combat_skip;
                                    }
                                    expect(members == original->company_units.size() && stealthy == members,
                                        std::string("gate-shaped droid team members retain their authored enabled stealth scalar at ") + std::string(when));
                                    const auto gate_skip = gate_born->actor_combat_skip(transport.id);
                                    expect(gate_skip && gate_skip.value(), std::string("gate-shaped droid team transport skips combat at ") + std::string(when));
                                }
                            };
                            check_droids("creation");
                            const eawr::platform::ThreadWorkerAdapter gate_executor(1);
                            for (unsigned gate_tick = 0; gate_tick < 3; ++gate_tick) {
                                const auto gate_stepped = gate_root.value().game()->step(gate_executor);
                                expect(bool(gate_stepped), "gate-shaped installed campaign steps");
                                if (!gate_stepped) break;
                            }
                            check_droids("the third galactic tick");
                        }
                    }
                }
            }
            // The retained stealth inputs survive the writes the AI makes to a company transport: separation from
            // its fleet, surface landing and surface launch (all ordinary admitted native operations).
            if (all_members_stealth && !lifecycle_checked) {
                auto made = gc::GalacticSession::create(checkpoint_game.galaxy().setup());
                expect(bool(made), "installed company lifecycle world creates");
                if (made) {
                    auto world = std::move(made).value();
                    // Reconstruct the same fixture, then resolve its transport
                    // by authored identity rather than borrowing a snapshot ID.
                    const auto initial = world.snapshot();
                    const auto actors = initial->actor_records();
                    const auto match = std::find_if(actors.begin(), actors.end(), [&](const auto& actor) {
                        return actor.original_type == row.original_type && actor.owner == row.owner
                            && actor.planet == row.planet && !actor.dead && !actor.delete_pending;
                    });
                    expect(match != actors.end(), "installed lifecycle fixture resolves its authored company transport");
                    if (match == actors.end()) continue;
                    lifecycle_checked = true;
                    const auto lifecycle_actor = match->id;
                    const auto skips = [&](std::string_view step) {
                        const auto value = world.snapshot()->actor_combat_skip(lifecycle_actor);
                        expect(value && value.value(), std::string("installed stealth company transport still skips combat after ") + std::string(step));
                    };
                    skips("creation");
                    gc::FleetId fleet_id{}; gc::PlayerId owner{}; gc::PlanetId orbit{}; std::size_t size{};
                    const auto locate = [&] {
                        fleet_id = 0;
                        for (const auto& fleet : world.snapshot()->fleets()) for (const auto& member : fleet.members) if (member.id == lifecycle_actor) {
                            fleet_id = fleet.id; owner = fleet.owner; orbit = fleet.orbit; size = fleet.members.size();
                        }
                    };
                    locate();
                    if (fleet_id && size > 1) {
                        const auto removed = world.admit_native_fleet(owner, gc::RemoveFleetMembers{fleet_id, {lifecycle_actor}});
                        bool separated = false;
                        if (removed && removed.value().admitted) {
                            const auto recreated = world.admit_native_fleet(owner, gc::CreateFleet{orbit, {lifecycle_actor}, 0});
                            separated = recreated && recreated.value().admitted;
                        }
                        if (separated) { ++lifecycle_steps; skips("separation from its fleet"); }
                        locate();
                    }
                    if (fleet_id) {
                        const auto removed = world.admit_native_fleet(owner, gc::RemoveFleetMembers{fleet_id, {lifecycle_actor}});
                        bool linked = false;
                        if (removed && removed.value().admitted) {
                            const auto landed = world.land_native_transport(owner, lifecycle_actor, orbit);
                            linked = landed && landed.value().linked;
                        }
                        if (linked) {
                            ++lifecycle_steps; skips("surface landing");
                            const auto launched = world.launch_native_transport(owner, lifecycle_actor);
                            if (launched && launched.value().admitted) { ++lifecycle_steps; skips("surface launch"); }
                        }
                    }
                }
            }
        }
        std::cout << "current representations campaign=" << name << " companies=" << companies << " squadrons=" << squadrons << '\n';
        for (const auto& [original, target] : {std::pair{"DS_Primary_Hyperdrive", 2},
                std::pair{"DS_Shield_Gen", 3}, std::pair{"DS_Superlaser_Core", 4}, std::pair{"DS_Durasteel", 5}}) {
            const auto binding = std::find_if(options.types.begin(), options.types.end(),
                [&](const auto& row) { return row.original_type == original; });
            expect(binding != options.types.end(), "stock tech upgrade retains its original binding");
            if (binding == options.types.end()) continue;
            for (const auto& location : setup.production->planets) {
                const auto value = std::find_if(location.offers.begin(), location.offers.end(),
                    [&](const auto& row) { return row.type == binding->id; });
                expect(value != location.offers.end() && value->kind == gc::ProductionKind::technology
                    && value->target_tech == target, "stock DS offer applies its authored numeric target 2-5");
            }
        }
        expect(std::any_of(setup.planets.begin(), setup.planets.end(), [&](const auto& planet) { return planet.owner == *options.solo_reference_human; }),
            "authored local forces establish owned planets");
        for (const auto& request : planned.value().forces()) {
            const auto* type = planned.value().original_type(request.type);
            const bool base = type && std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_STAR_BASE") != type->behavior.end();
            const auto producer = std::find_if(setup.production->planets.begin(), setup.production->planets.end(),
                [&](const auto& row) { return row.planet == request.planet; });
            if (base) expect(producer != setup.production->planets.end() && producer->space_level >= type->base_level.value_or(0), "authored station reaches its location");
            else expect(std::any_of(setup.census->objects.begin(), setup.census->objects.end(), [&](const auto& row) {
                return row.original_type == request.type && row.owner == request.owner && row.planet == request.planet;
            }), "authored starting original retains owner and location");
        }
        for (const auto& state : setup.control->state)
            expect(state.initialized && state.current_player == state.target_player && state.current == state.target, "complete tick-zero allegiance");
        const auto identities = eawr::checkpoint::game_identities(checkpoint_game.galaxy().setup());
        const auto save = eawr::checkpoint::save_game_checkpoint(checkpoint_game, identities);
        if (!save) throw std::runtime_error(eawr::core::format_diagnostic(save.error()));
        const auto saved = save.value();
        std::vector<std::string> reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto loaded = eawr::checkpoint::load_game_checkpoint(saved, identities, load_options, executor);
            if (!loaded) throw std::runtime_error(eawr::core::format_diagnostic(loaded.error()));
            auto restored = std::move(loaded).value();
            for (const auto id : stealth_hero_fleets)
                expect(restored.session.galaxy().snapshot()->fleet_combat_skip(id).value(),
                    "installed constructed hero fleet retains live stealth after fresh restore");
            expect(eawr::checkpoint::save_game_checkpoint(restored.session, identities).value() == saved, "stock checkpoint exact bytes");
            std::vector<std::string> hashes;
            for (int tick = 0; tick < 3; ++tick) {
                auto step = restored.session.step(executor);
                if (!step) throw std::runtime_error(eawr::core::format_diagnostic(step.error()));
                hashes.push_back(step.value().state_hash.get());
            }
            if (workers == 1) reference = hashes; else expect(hashes == reference, "stock continuation agrees at 1/2/4/8");
        }
        eawr::platform::LiveGameSession::Options live_options; live_options.workers = 2;
        live_options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
        expect(campaign.game()->completed_tick() == 0, "retained startup root remains initialized at tick zero");
        auto live = eawr::platform::LiveGameSession::start(std::move(campaign), live_options);
        if (!live) throw std::runtime_error(eawr::core::format_diagnostic(live.error()));
        expect(live.value()->frame().latest != nullptr, "retained root publishes live snapshot"); live.value()->stop();
        if (source->name == "Sandbox_Equal_Footing_Underworld") {
            // Exercise the same plan-backed provider after exact checkpoint restoration.
            auto coop_options = options;
            coop_options.mode = cp::CampaignSetupMode::multiplayer;
            coop_options.rules_flavour = cp::CampaignRulesFlavour::single_player;
            auto teammate = *std::find_if(coop_options.seats.begin(), coop_options.seats.end(),
                [](const auto& seat) { return seat.kind == gc::SeatKind::human; });
            teammate.seat_id = {999}; teammate.lobby_slot = static_cast<std::uint32_t>(coop_options.seats.size());
            coop_options.seats.push_back(teammate);
            auto coop_plan = cp::plan_live_campaign_setup(filesystem, data, types, name, coop_options, "Normal_Default").value();
            auto fresh_coop = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog,
                data, types, coop_plan, "Normal_Default", false).value();
            cp::ConflictRecord policy_conflict; policy_conflict.id = 777;
            const auto location = std::find_if(coop_plan.locations().begin(), coop_plan.locations().end(),
                [](const auto& row) { return row.planet.has_value(); });
            if (location == coop_plan.locations().end()) throw std::runtime_error("co-op fixture needs a planet");
            policy_conflict.planet = location->planet->id;
            const auto fresh_policy = fresh_coop->services()->retreat_policy(policy_conflict);
            auto& coop_game = eawr::platform::AgreedCampaignAccess::session(*fresh_coop);
            const auto coop_ids = eawr::checkpoint::game_identities(coop_game.galaxy().setup());
            const auto coop_bytes = eawr::checkpoint::save_game_checkpoint(coop_game, coop_ids).value();
            auto restored_coop = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog,
                data, types, coop_plan, "Normal_Default", false, {}, false, coop_bytes).value();
            const auto restored_policy = restored_coop->services()->retreat_policy(policy_conflict);
            expect(fresh_coop->layout().networked_transport == true && restored_coop->layout().networked_transport == true
                && fresh_policy && restored_policy && !fresh_policy->multiplayer && *fresh_policy == *restored_policy,
                "networked SP-rules co-op retains its retreat policy across exact checkpoint restore");
            auto prepared = eawr::platform::PreparedLiveCampaign::create(filesystem_owner, catalog.catalog, data,
                types, name, options, "Normal_Default");
            if (!prepared) throw std::runtime_error(eawr::core::format_diagnostic(prepared.error()));
            const auto initial = prepared.value()->snapshot();
            expect(prepared.value()->plan().forces().size() == planned.value().forces().size()
                && prepared.value()->layout().planets == setup.planets, "opaque startup publishes the same initialized layout");
            auto transferred = eawr::platform::LiveGameSession::start(std::move(prepared).value(), live_options);
            if (!transferred) throw std::runtime_error(eawr::core::format_diagnostic(transferred.error()));
            expect(transferred.value()->frame().latest == initial,
                "opaque owner transfer retains the exact prepared snapshot without recreating startup");
            transferred.value()->stop();
        }
        std::cout << "stock live root " << name << " forces=" << planned.value().forces().size() << '\n';
    }
    if (all_mp || solo_sources) return;
    expect(installed_stealth_hero_fleet, "installed automatic stealth hero has a recursively stealthed fleet");
    expect(installed_stealth_company, "installed stock includes an all-stealth company transport that skips combat");
    expect(droid_teams_seen > 0 && gate_droid_teams_seen > 0, "installed stock exercised the droid team in the ordinary and the gate-shaped campaign");
    expect(lifecycle_checked && lifecycle_steps > 0, "installed company lifecycle exercised a real separation, landing or launch");
    std::cout << "company lifecycle steps=" << lifecycle_steps << '\n';
}
// Co-op host restore (rig run 2026-11-08): a co-op save made after the AI has played did not restore through the lobby
// host path (PreparedLiveCampaign::from_plan with native AI installed and the exact checkpoint bytes): the room refused
// "native restore failed: [EAWR-GCAI-RUNTIME-0001] galactic AI stock provider absent: actual typed actor/current
// representation". The existing co-op restore case above installs no native AI and saves at tick zero.
// `workers` > 0 steps the live game on that many worker threads, as the viewer's live session does (0: inline). `earlier` lists
// more ticks (below `ticks`) at which the same running game is also saved and restored, so one run answers "from which tick on".
void installed_coop_native_ai_restore(const std::string& name, std::uint64_t ticks, const bool coop = true,
                                      const std::size_t workers = 0, std::vector<std::uint64_t> earlier = {}) {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: co-op native AI restore requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mount = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        if (!mount) throw std::runtime_error(eawr::core::format_diagnostic(mount.error()));
        mounts.push_back(std::move(mount).value().mount);
    }
    const auto filesystem_owner = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto& filesystem = *filesystem_owner;
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    const auto* source = data.campaign(name);
    if (!source) throw std::runtime_error("campaign " + name + " is not installed");
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool local = faction.name == source->starting_active_player;
        if (local) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
    }
    std::vector<std::string> originals;
    for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    for (const auto& original : originals) options.types.push_back({options.types.size() + 1, original});
    // The lobby's shape: the entry played as co-op, two humans on the one human faction, the other factions AI.
    // `coop` false keeps the ordinary single-player shape (one human), to tell a co-op-only failure from any AI save.
    if (coop) {
        options.mode = cp::CampaignSetupMode::multiplayer;
        // The lobby follows the entry (derive_local): a multiplayer entry keeps its multiplayer rules, a single-player one co-op rules.
        options.rules_flavour = source->is_multiplayer.value_or(false) ? cp::CampaignRulesFlavour::multiplayer : cp::CampaignRulesFlavour::single_player;
        auto teammate = *std::find_if(options.seats.begin(), options.seats.end(),
            [](const auto& seat) { return seat.kind == gc::SeatKind::human; });
        teammate.seat_id = {999}; teammate.lobby_slot = static_cast<std::uint32_t>(options.seats.size());
        options.seats.push_back(teammate);
    }
    auto plan = cp::plan_live_campaign_setup(filesystem, data, types, name, options, "Normal_Default");
    if (!plan) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(plan.error()));
    eawr::core::degradation::begin_session({});
    auto fresh = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog, data, types,
        plan.value(), "Normal_Default");
    if (!fresh) throw std::runtime_error(name + ": " + eawr::core::format_diagnostic(fresh.error()));
    expect(fresh.value()->native_ai_installed() && !fresh.value()->native_ai_players().empty(),
        "the co-op campaign installs native AI like the lobby host does");
    {
        // #8687 / #6917: every AI player installed with the type None is one ledger row (code EAWR-GCAI-TYPE-0001), by faction.
        std::uint64_t none_players{};
        for (const auto& installed : fresh.value()->native_ai_players())
            if (installed.player_type == "None" || installed.player_type == "NONE") ++none_players;
        std::uint64_t ledger_rows{};
        for (const auto& entry : eawr::core::degradation::snapshot().classes)
            if (entry.code == "EAWR-GCAI-TYPE-0001") ledger_rows += entry.objects;
        expect(ledger_rows == none_players, "each native AI player of type None files one EAWR-GCAI-TYPE-0001 ledger row");
    }
    auto& game = eawr::platform::AgreedCampaignAccess::session(*fresh.value());
    const eawr::sim::InlineExecutor inline_executor;
    std::optional<eawr::platform::ThreadWorkerAdapter> worker_executor;
    if (workers) worker_executor.emplace(workers);
    const eawr::sim::PartitionExecutor& executor = worker_executor
        ? static_cast<const eawr::sim::PartitionExecutor&>(*worker_executor) : static_cast<const eawr::sim::PartitionExecutor&>(inline_executor);
    earlier.push_back(ticks);
    std::sort(earlier.begin(), earlier.end());
    earlier.erase(std::unique(earlier.begin(), earlier.end()), earlier.end());
    for (const auto target : earlier) {
        while (game.completed_tick() < target) {
            auto step = game.step(executor);
            if (!step) throw std::runtime_error(name + " tick " + std::to_string(game.completed_tick()) + ": " + eawr::core::format_diagnostic(step.error()));
        }
        const auto identities = eawr::checkpoint::game_identities(game.galaxy().setup());
        const auto saved = eawr::checkpoint::save_game_checkpoint(game, identities);
        if (!saved) throw std::runtime_error(name + " save: " + eawr::core::format_diagnostic(saved.error()));
        // What GalacticLobbyBackend's restore_session does for the host (and the guest): native AI on, the saved bytes exact.
        auto restored = eawr::platform::PreparedLiveCampaign::from_plan(filesystem_owner, catalog.catalog, data, types,
            plan.value(), "Normal_Default", true, {300, 1, 3, 3, 300, 1}, false, saved.value());
        expect(restored.has_value(), name + ": a co-op save made after " + std::to_string(target)
            + " ticks restores with native AI installed" + (restored ? std::string{}
                : " (" + eawr::core::format_diagnostic(restored.error()) + ")"));
        if (restored) {
            const auto& copy = eawr::platform::AgreedCampaignAccess::session(*restored.value());
            expect(copy.completed_tick() == game.completed_tick() && copy.state_sha256() == game.state_sha256(),
                "the restored co-op session has the saved tick and state hash");
            expect(restored.value()->native_ai_installed(), "the restored co-op session keeps its native AI");
        }
        std::cout << "native AI restore campaign=" << name << " shape=" << (coop ? "coop" : "single-player") << " workers=" << workers
            << " ticks=" << target << (restored ? " restored" : " REFUSED") << '\n';
    }
}
std::string lower(std::string_view text) {
    std::string result(text);
    for (char& c : result) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return result;
}

// The start owners follow the setup's own placement and control order where one planet holds records of two sides.
void start_owner_order() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-start-owners-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [&](const char* path, const std::string& value) {
        std::filesystem::create_directories((root / path).parent_path());
        std::ofstream output(root / path);
        output << value;
        expect(output.good(), "start owner fixture is written");
    };
    write("Data/XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    const std::vector<std::string> planets{"Structure", "Companies", "Orbit", "Nothing", "Unknown", "Carried", "Bases"};
    std::string objects = "<Objects>";
    std::string locations;
    for (const auto& name : planets) {
        const bool inaccessible = name == "Orbit" || name == "Nothing" || name == "Carried";
        objects += "<Planet Name=\"" + name + "\"><Behavior>PLANET</Behavior><Planet_Surface_Accessible>"
            + (inaccessible ? "No" : "Yes") + "</Planet_Surface_Accessible></Planet>";
        locations += (locations.empty() ? "" : ",") + name;
    }
    objects += R"XML(
      <Container Name="Galactic_Fleet"><Behavior>FLEET</Behavior></Container>
      <Squadron Name="Galactic_Squadron"><Behavior>SQUADRON</Behavior></Squadron>
      <SpaceUnit Name="Ship"><Behavior>DUMMY_STARSHIP</Behavior></SpaceUnit>
      <SpaceUnit Name="Hidden_Ship"><Behavior>DUMMY_STARSHIP</Behavior>
        <Abilities><Galactic_Stealth_Ability Name="Hide"/></Abilities></SpaceUnit>
      <SpecialStructure Name="Mine"><Behavior>DUMMY_GROUND_STRUCTURE</Behavior></SpecialStructure>
      <StarBase Name="Station"><Behavior>DUMMY_STAR_BASE</Behavior><Base_Level>2</Base_Level></StarBase>
      <TransportUnit Name="Carrier"><Behavior>TRANSPORT</Behavior></TransportUnit>
      <GroundInfantry Name="Trooper"><Behavior>LAND_UNIT</Behavior></GroundInfantry>
      <GroundCompany Name="Company"><Behavior>DUMMY_GROUND_COMPANY</Behavior>
        <Company_Transport_Unit>Carrier</Company_Transport_Unit><Company_Units>Trooper</Company_Units></GroundCompany>
    </Objects>)XML";
    write("Data/XML/Objects.xml", objects);
    write("Data/XML/FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("Data/XML/Factions.xml", R"XML(<Factions><Faction Name="A"><Is_Playable>Yes</Is_Playable></Faction>
      <Faction Name="B"><Is_Playable>Yes</Is_Playable></Faction>
      <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>)XML");
    const std::vector<std::array<const char*, 3>> forces{
        {"A", "Structure", "Mine"}, {"B", "Structure", "Company"},
        {"A", "Companies", "Company"}, {"B", "Companies", "Company"},
        {"B", "Orbit", "Hidden_Ship"}, {"A", "Orbit", "Ship"}, {"B", "Orbit", "Ship"},
        {"B", "Nothing", "Trooper"}, {"A", "Nothing", "Ship"},
        {"A", "Unknown", "Station"}, {"Nobody", "Unknown", "Station"},
        {"A", "Carried", "Company"},
        {"A", "Bases", "Station"}, {"B", "Bases", "Station"}};
    std::string campaign = "<Campaigns><Campaign Name=\"Order\"><Locations>" + locations + "</Locations>";
    for (const auto& [faction, planet, type] : forces)
        campaign += std::string("<Starting_Forces>") + faction + ", " + planet + ", " + type + "</Starting_Forces>";
    write("Data/XML/CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write("Data/XML/Campaigns.xml", campaign + "</Campaign></Campaigns>");
    write("Data/XML/HardPointDataFiles.xml", "<Hard_Point_Files/>");
    write("Data/XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("Data/XML/AbilityFiles.xml", "<AbilityFiles/>");
    write("Data/XML/TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Data/XML/GameConstants.xml",
        "<GameConstants><Max_Ground_Forces_On_Planet>3</Max_Ground_Forces_On_Planet></GameConstants>");
    {
        eawr::vfs::MountSpec mount;
        mount.layer_id = "start-owners";
        mount.data_root = root / "Data";
        const auto files = eawr::vfs::Vfs::mount(std::vector{mount}).value();
        const auto catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
        const auto data = eawr::data::galactic::load_galactic_data(files, catalog.catalog).value();
        const auto* source = data.campaign("Order");
        if (source == nullptr) throw std::runtime_error("start owner fixture has no campaign");
        const auto owners = cp::campaign_start_owners(data, catalog.catalog, *source);
        const std::vector<std::string> expected{"A", "A", "A", "A", "A", "A", "B"};
        expect(owners.size() == planets.size(), "one start owner per fixture planet");
        for (std::size_t i = 0; i < owners.size() && i < expected.size(); ++i)
            expect(owners[i] == expected[i], planets[i] + ": start owner '" + owners[i] + "', expected '" + expected[i] + "'");
    }
    eawr::testing::remove_temp_directory(root);
}

// #8174: a type authored for a build tab whose production row cannot be built directly is noted (EAWR-LOAD-1240) with its
// reason, once; an offered type and a type without a build tab are not. Reads the providers compiled into this file.
void unoffered_build_tab_notes() {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-build-tab-notes-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [&](const char* path, const std::string& value) {
        std::filesystem::create_directories((root / path).parent_path());
        std::ofstream output(root / path);
        output << value;
        expect(output.good(), "build tab fixture is written");
    };
    const auto row = [](const char* element, const char* name, const char* behavior, const char* extra) {
        return std::string("<") + element + " Name=\"" + name + "\"><Behavior>" + behavior + "</Behavior><Build_Cost_Credits>100</Build_Cost_Credits>"
            + "<Required_Ground_Base_Level>1</Required_Ground_Base_Level>" + extra + "</" + element + ">";
    };
    const std::string tab = "<Build_Tab_Land_Units>Yes</Build_Tab_Land_Units>";
    write("Data/XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("Data/XML/Objects.xml", "<Objects>" + row("GroundCompany", "Offered", "DUMMY_GROUND_COMPANY", tab.c_str())
        + row("GroundCompany", "Untabbed_Member", "DUMMY_GROUND_COMPANY", "") + row("GroundCompany", "Member", "DUMMY_GROUND_COMPANY", tab.c_str())
        + row("TransportUnit", "Carrier", "TRANSPORT", tab.c_str()) + row("GroundCompany", "Staged", "DUMMY_GROUND_COMPANY", tab.c_str())
        + row("GroundBase", "Base", "DUMMY_GROUND_BASE", tab.c_str()) + row("GroundInfantry", "Plain", "LAND_UNIT", tab.c_str())
        + row("GroundCompany", "Rowless", "DUMMY_GROUND_COMPANY", tab.c_str()) + "</Objects>");
    write("Data/XML/FactionFiles.xml", "<Faction_Files/>"); write("Data/XML/CampaignFiles.xml", "<Campaign_Files/>");
    write("Data/XML/HardPointDataFiles.xml", "<Hard_Point_Files/>"); write("Data/XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    {
        eawr::vfs::MountSpec mount;
        mount.layer_id = "build-tab-notes";
        mount.data_root = root / "Data";
        const auto files = eawr::vfs::Vfs::mount(std::vector{mount}).value();
        cp::Prepared prepared;
        prepared.catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value().catalog;
        const auto types = eawr::units::galactic_type_table(prepared.catalog);
        struct Row { const char* name; bool direct, cinematic, member; const char* reason; eawr::core::LoadCategory category; };
        using eawr::core::LoadCategory;
        const std::vector<Row> rows{{"Offered", true, false, false, nullptr, LoadCategory::retail_accepts},
            {"Untabbed_Member", false, false, true, nullptr, LoadCategory::retail_accepts},
            {"Member", false, false, true, "company or squadron member", LoadCategory::retail_accepts},
            {"Carrier", false, false, false, "a transport", LoadCategory::retail_accepts},
            {"Staged", true, true, false, "Cinematic_Object_Only", LoadCategory::retail_accepts},
            {"Base", false, false, false, "ground base type", LoadCategory::retail_accepts},
            {"Plain", false, false, false, "names no role", LoadCategory::unknown_degrade}};
        cp::OfferMemo memo;
        for (const auto& item : rows) {
            const auto* type = types.find(item.name);
            if (!type) throw std::runtime_error(std::string("build tab fixture has no type ") + item.name);
            gc::ProductionOffer offer; offer.direct_build_allowed = item.direct; offer.cinematic = item.cinematic;
            const auto block = cp::row_block(*type, offer, item.member);
            cp::note_unoffered_build_tab(prepared, memo, *type, &block);
        }
        cp::note_unoffered_build_tab(prepared, memo, *types.find("Rowless"), nullptr);
        prepared.load_collector.merge(prepared.load_buffer);
        const auto notes = prepared.load_collector.snapshot();
        const auto check = [&](const std::string& name, const char* reason, const LoadCategory category) {
            const auto noted = std::count_if(notes.begin(), notes.end(), [&](const auto& note) { return note.object == name; });
            expect(noted == (reason ? 1 : 0), name + (reason ? ": is noted once" : ": is not noted"));
            if (reason) expect(std::any_of(notes.begin(), notes.end(), [&](const auto& note) {
                return note.object == name && note.code == "EAWR-LOAD-1240" && note.tag == "Build_Tab_Land_Units"
                    && note.classification == category && note.retail.find(reason) != std::string::npos;
            }), name + ": the note gives its reason");
        };
        for (const auto& item : rows) check(item.name, item.reason, item.category);
        check("Rowless", "no production row", LoadCategory::retail_accepts);
    }
    eawr::testing::remove_temp_directory(root);
}

// #8174: Required_Planets closes a type's row on the planets it does not name, the campaign's first planet here. That is no reason
// for a note: the type is offered on the planet it names. Runs the setup's own production pass over a two-planet campaign.
// `tags` stands in the sabotage and in the siphon ability. Both must then hold the absence `low` to `high` (#12665, #13618).
void required_planets_build_tab_note(const std::string& tags, const eawr::sim::math::Fixed low, const eawr::sim::math::Fixed high) {
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-required-planets-note-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [&](const char* path, const std::string& value) {
        std::filesystem::create_directories((root / path).parent_path());
        std::ofstream output(root / path);
        output << value;
        expect(output.good(), "required planets fixture is written");
    };
    const auto row = [&tags](const char* element, const char* name, const char* behavior) {
        return std::string("<") + element + " Name=\"" + name + "\"><Behavior>" + behavior + "</Behavior><Affiliation>A</Affiliation>"
            + (std::string_view(name) == "Local" ? "<Variant_Of_Existing_Type>Blocker_Base</Variant_Of_Existing_Type>"
                : "<Prevents_Minor_Credit_Siphons>No</Prevents_Minor_Credit_Siphons>") +
            "<Build_Cost_Credits>100</Build_Cost_Credits><Build_Time_Seconds>10</Build_Time_Seconds>"
            "<Required_Ground_Base_Level>1</Required_Ground_Base_Level><Required_Planets>Second</Required_Planets>"
            "<Build_Tab_Land_Units>Yes</Build_Tab_Land_Units>"
            "<Abilities><Galactic_Sabotage_Ability Name=\"Unlisted_Sab\"><Activation_Style>Ground_Activated</Activation_Style>"
            + tags + "</Galactic_Sabotage_Ability><Siphon_Credits_Ability Name=\"Listed_Siphon\">" + tags + "</Siphon_Credits_Ability>"
            "<Hack_Super_Weapon_Ability Name=\"Unlisted_Hack\"><Activation_Style>Ground_Activated</Activation_Style></Hack_Super_Weapon_Ability>"
            "</Abilities></" + element + ">";
    };
    const auto planet = [](const char* name, const char* position) {
        return std::string("<Planet Name=\"") + name + "\"><Behavior>PLANET</Behavior><Galactic_Position>" + position + "</Galactic_Position>"
            "<Planet_Surface_Accessible>Yes</Planet_Surface_Accessible></Planet>";
    };
    write("Data/XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    write("Data/XML/Objects.xml", "<Objects>" + planet("First", "0, 0, 0") + planet("Second", "100, 0, 0") + row("GroundCompany", "Local", "DUMMY_GROUND_COMPANY")
        + row("TransportUnit", "Carrier", "TRANSPORT")
        + "<GroundCompany Name=\"Blocker_Base\"><Prevents_Minor_Credit_Siphons>Yes</Prevents_Minor_Credit_Siphons></GroundCompany></Objects>");
    write("Data/XML/FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("Data/XML/Factions.xml", R"XML(<Factions>
      <Faction Name="A"><Is_Playable>Yes</Is_Playable><Benefits_From_Corruption>No</Benefits_From_Corruption></Faction>
      <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>)XML");
    write("Data/XML/CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write("Data/XML/Campaigns.xml", "<Campaigns><Campaign Name=\"Pair\"><Locations>First,Second</Locations></Campaign></Campaigns>");
    write("Data/XML/HardPointDataFiles.xml", "<Hard_Point_Files/>"); write("Data/XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("Data/XML/AbilityFiles.xml", "<AbilityFiles/>"); write("Data/XML/TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Data/XML/GameConstants.xml", "<GameConstants><Activated_Siphon_Credits_Ability_Names>Listed_Siphon"
        "</Activated_Siphon_Credits_Ability_Names></GameConstants>");
    {
        eawr::vfs::MountSpec mount;
        mount.layer_id = "required-planets-note";
        mount.data_root = root / "Data";
        const auto files = eawr::vfs::Vfs::mount(std::vector{mount}).value();
        const auto owned = std::make_shared<cp::Prepared>();
        auto& prepared = *owned;
        prepared.catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value().catalog;
        prepared.data = eawr::data::galactic::load_galactic_data(files, prepared.catalog).value();
        prepared.starting.types = eawr::units::galactic_type_table(prepared.catalog);
        prepared.starting.bindings = {{1, "Carrier"}, {2, "Local"}};
        prepared.production_speed = prepared.ai_time = eawr::sim::math::Fixed::from_integer(1).value();
        cp::CampaignSetupOptions options;
        options.players = {{{1, 1, 0}, "A", true}, {{2, 2, 0}, "Neutral", true}};
        options.types = prepared.starting.bindings;
        const auto plan = cp::plan_campaign_setup(prepared.data, prepared.starting.types, "Pair", options);
        if (!plan) throw std::runtime_error("required planets fixture: " + eawr::core::format_diagnostic(plan.error()));
        auto setup = plan.value().galaxy();
        setup.production.emplace(); setup.control.emplace(); setup.player_economy.emplace();
        for (const auto& location : plan.value().locations()) {
            gc::PlanetProduction production; production.planet = location.planet->id;
            gc::ControlPlanet control; control.planet = production.planet;
            gc::PlanetControl state; state.planet = production.planet; state.target_player = 1;
            setup.production->planets.push_back(std::move(production));
            setup.control->planets.push_back(std::move(control)); setup.control->state.push_back(state);
        }
        const auto completed = cp::complete_production(prepared, plan.value(), setup);
        if (!completed) throw std::runtime_error("required planets fixture: " + eawr::core::format_diagnostic(completed.error()));
        std::vector<bool> open;
        for (const auto& at : completed.value().planets) for (const auto& offered : at.offers)
            if (offered.type == 2) open.push_back(offered.direct_build_allowed);
        expect(open == std::vector<bool>{false, true}, "the type is closed on the first planet and open on the one it names");
        prepared.load_collector.merge(prepared.load_buffer);
        const auto notes = prepared.load_collector.snapshot();
        const auto noted = [&](const std::string_view name) {
            return std::count_if(notes.begin(), notes.end(),
                [&](const auto& note) { return note.code == "EAWR-LOAD-1240" && note.object == name; });
        };
        expect(noted("Local") == 0, "a type offered on the planet it names is not noted");
        expect(noted("Carrier") == 1, "a transport with Required_Planets is still noted once");
        expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) {
            return note.object == "Carrier" && note.retail.find("a transport") != std::string::npos;
        }), "the transport's note gives its own reason");

        // The same synthetic campaign activates only the siphon by name. Its ground abilities must still reach computer players.
        prepared.constants = eawr::data::load_document(files, "data/xml/gameconstants.xml").value();
        cp::CampaignSetupServices services;
        cp::install_live_ability_services(services, owned);
        setup.census.emplace().types = {{2, {}, 0}};
        setup.economy_corruption.emplace();
        const auto host = services.ability_host(plan.value(), setup);
        if (!host) throw std::runtime_error(eawr::core::format_diagnostic(host.error()));
        const auto& profiles = host.value().profiles;
        expect(profiles.size() == 1 && profiles.front().sabotage && profiles.front().sabotage->name == "UNLISTED_SAB"
            && profiles.front().hack && profiles.front().hack->name == "UNLISTED_HACK"
            && profiles.front().ground_activated == std::vector{gc::AbilityKind::superweapon_hack, gc::AbilityKind::structure_sabotage},
            "live setup retains both unlisted ground abilities for computer landings");
        // WGCH-77: a computer player's saboteur stays away for the ability's own time. Causes_Despawn changes nothing.
        gc::SabotageAbilityProfile expected; expected.name = "UNLISTED_SAB"; expected.respawn_minimum = low; expected.respawn_maximum = high;
        expect(profiles.size() == 1 && profiles.front().sabotage == expected, "live setup reads the sabotage ability's own absence: " + tags);
        // WGCH-210: the siphon reads its pair as the sabotage does.
        expect(host.value().siphon_preventing_types == std::vector<gc::TypeId>{2}, "live setup reads the siphon prevention through the type's base");
        const auto* siphon = profiles.size() == 1 && profiles.front().siphon ? &*profiles.front().siphon : nullptr;
        expect(siphon && siphon->name == "LISTED_SIPHON" && siphon->respawn_minimum == low && siphon->respawn_maximum == high,
            "live setup reads the siphon ability's own absence: " + tags);
    }
    eawr::testing::remove_temp_directory(root);
}

void required_planets_with_sabotage_times() {
    const auto f = [](const std::int64_t n) { return eawr::sim::math::Fixed::from_integer(n).value(); };
    const std::string low = "<Min_Respawn_Time>", high = "<Max_Respawn_Time>", end = "</Min_Respawn_Time>", stop = "</Max_Respawn_Time>";
    required_planets_build_tab_note("", {}, {});
    required_planets_build_tab_note("<Causes_Despawn>No</Causes_Despawn>", {}, {});
    required_planets_build_tab_note("<Causes_Despawn>Perhaps</Causes_Despawn>", {}, {});
    required_planets_build_tab_note(low + "30.5" + end + high + "40" + stop, eawr::sim::math::Fixed::from_ratio(61, 2).value(), f(40));
    required_planets_build_tab_note(low + "200" + end + high + "100" + stop, f(100), f(200)); // inverted: swapped
    required_planets_build_tab_note(low + "100" + end, {}, f(100));
    required_planets_build_tab_note(high + "300" + stop, {}, f(300));
    required_planets_build_tab_note(low + "-5" + end + high + "-1" + stop, {}, {});
}

// #12847: planets whose offers take equal inputs share one table, and a planet that differs in a single input has its own. Ten planets
// of a small mod: each input that a type can read makes one of them differ. The rows, the income basis and the load notes are those of
// a start that works every planet out by itself.
void equal_planets_share_their_offers() {
    using Fixed = eawr::sim::math::Fixed;
    const auto root = std::filesystem::temp_directory_path()
        / ("eawr-shared-offers-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [&](const char* path, const std::string& value) {
        std::filesystem::create_directories((root / path).parent_path());
        std::ofstream output(root / path);
        output << value;
        expect(output.good(), "shared offers fixture is written");
    };
    const std::vector<std::string> names{"Plain", "Twin", "Higher", "Foreign", "Yards", "Mirror", "Named", "Placed", "Unplaced", "Docks"};
    std::string objects = "<Objects>", locations;
    for (std::size_t i = 0; i < names.size(); ++i) {
        objects += "<Planet Name=\"" + names[i] + "\"><Behavior>PLANET</Behavior><Galactic_Position>" + std::to_string(i * 50)
            + ", 0, 0</Galactic_Position><Planet_Surface_Accessible>Yes</Planet_Surface_Accessible></Planet>";
        locations += (i ? "," : "") + names[i];
    }
    write("Data/XML/GameObjectFiles.xml", "<Game_Object_Files><File>Objects.xml</File></Game_Object_Files>");
    // The hull reads the starbase level and counts yards and docks, the local company names a planet in another letter case, and the
    // marked structure needs an initial placement. A negative tech level is noted once, whatever number of planets offers it.
    write("Data/XML/Objects.xml", objects + R"XML(
      <SpecialStructure Name="Yard"><Behavior>DUMMY_GROUND_STRUCTURE</Behavior><Affiliation>A</Affiliation>
        <Build_Cost_Credits>100</Build_Cost_Credits><Build_Time_Seconds>10</Build_Time_Seconds><Tech_Level>-1</Tech_Level></SpecialStructure>
      <SpecialStructure Name="Dock"><Behavior>DUMMY_ORBITAL_STRUCTURE</Behavior><Affiliation>B</Affiliation>
        <Build_Cost_Credits>100</Build_Cost_Credits><Build_Time_Seconds>10</Build_Time_Seconds>
        <Required_Star_Base_Level>1</Required_Star_Base_Level></SpecialStructure>
      <SpaceUnit Name="Hull"><Behavior>DUMMY_STARSHIP</Behavior><Affiliation>A</Affiliation><Tech_Level>0</Tech_Level>
        <Build_Cost_Credits>100</Build_Cost_Credits><Build_Time_Seconds>120</Build_Time_Seconds>
        <Required_Star_Base_Level>1</Required_Star_Base_Level><Required_Special_Structures>Yard | Dock</Required_Special_Structures>
        <Build_Time_Reduced_By_Multiple_Factories>Yes</Build_Time_Reduced_By_Multiple_Factories></SpaceUnit>
      <GroundCompany Name="Local"><Behavior>DUMMY_GROUND_COMPANY</Behavior><Affiliation>A</Affiliation>
        <Build_Cost_Credits>100</Build_Cost_Credits><Build_Time_Seconds>10</Build_Time_Seconds>
        <Required_Ground_Base_Level>1</Required_Ground_Base_Level><Required_Planets>NAMED</Required_Planets></GroundCompany>
      <SpecialStructure Name="Marked"><Behavior>DUMMY_GROUND_STRUCTURE</Behavior><Affiliation>A</Affiliation>
        <Build_Cost_Credits>100</Build_Cost_Credits><Build_Time_Seconds>10</Build_Time_Seconds>
        <Build_Requires_Initial_Placement>Yes</Build_Requires_Initial_Placement></SpecialStructure>
    </Objects>)XML");
    write("Data/XML/FactionFiles.xml", "<Faction_Files><File>Factions.xml</File></Faction_Files>");
    write("Data/XML/Factions.xml", R"XML(<Factions>
      <Faction Name="A"><Is_Playable>Yes</Is_Playable><Benefits_From_Corruption>No</Benefits_From_Corruption></Faction>
      <Faction Name="B"><Is_Playable>Yes</Is_Playable><Benefits_From_Corruption>No</Benefits_From_Corruption></Faction>
      <Faction Name="Neutral"><Is_Neutral>Yes</Is_Neutral></Faction></Factions>)XML");
    write("Data/XML/CampaignFiles.xml", "<Campaign_Files><File>Campaigns.xml</File></Campaign_Files>");
    write("Data/XML/Campaigns.xml", "<Campaigns><Campaign Name=\"Ten\"><Locations>" + locations + "</Locations></Campaign></Campaigns>");
    write("Data/XML/HardPointDataFiles.xml", "<Hard_Point_Files/>"); write("Data/XML/SFXEventFiles.xml", "<SFXEvent_Files/>");
    write("Data/XML/AbilityFiles.xml", "<AbilityFiles/>"); write("Data/XML/TradeRouteFiles.xml", "<Trade_Route_Files/>");
    write("Data/XML/GameConstants.xml", "<GameConstants/>");
    {
        eawr::vfs::MountSpec mount;
        mount.layer_id = "shared-offers";
        mount.data_root = root / "Data";
        const auto files = eawr::vfs::Vfs::mount(std::vector{mount}).value();
        cp::Prepared prepared;
        prepared.catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value().catalog;
        prepared.data = eawr::data::galactic::load_galactic_data(files, prepared.catalog).value();
        prepared.starting.types = eawr::units::galactic_type_table(prepared.catalog);
        constexpr gc::TypeId yard = 1, dock = 2, hull = 3, local = 4, marked = 5;
        prepared.starting.bindings = {{yard, "Yard"}, {dock, "Dock"}, {hull, "Hull"}, {local, "Local"}, {marked, "Marked"}};
        for (const auto& binding : prepared.starting.bindings) prepared.identities.emplace(cp::key(binding.original_type), binding.id);
        prepared.production_speed = Fixed::from_integer(1).value(); prepared.ai_time = Fixed::from_integer(2).value();
        for (std::size_t i = 0; i < prepared.base_time.size(); ++i) prepared.base_time[i] = Fixed::from_integer(static_cast<std::int64_t>(i) + 1).value();
        cp::CampaignSetupOptions options;
        options.players = {{{1, 1, 0}, "A", true}, {{2, 2, 0}, "B", true}, {{3, 3, 0}, "Neutral", true}};
        options.types = prepared.starting.bindings;
        const auto plan = cp::plan_campaign_setup(prepared.data, prepared.starting.types, "Ten", options);
        if (!plan) throw std::runtime_error("shared offers fixture: " + eawr::core::format_diagnostic(plan.error()));
        auto setup = plan.value().galaxy();
        setup.production.emplace(); setup.control.emplace(); setup.player_economy.emplace();
        for (const auto& location : plan.value().locations()) {
            gc::PlanetProduction production; production.planet = location.planet->id;
            gc::ControlPlanet control; control.planet = production.planet; control.starbase.level = 1;
            gc::PlanetControl state; state.planet = production.planet; state.target_player = 1;
            setup.production->planets.push_back(std::move(production));
            setup.control->planets.push_back(std::move(control)); setup.control->state.push_back(state);
        }
        const auto at = [&](const std::string_view name) {
            const auto& all = plan.value().locations();
            const auto found = std::find_if(all.begin(), all.end(), [&](const auto& row) { return row.original_type == name; });
            if (found == all.end()) throw std::runtime_error("shared offers fixture has no planet " + std::string(name));
            return static_cast<std::size_t>(found - all.begin());
        };
        eawr::sim::EntityId next = 1000;
        const auto build = [&](const std::string_view name, const gc::TypeId type, const gc::ProductionKind kind = gc::ProductionKind::structure) {
            gc::ProductionObject object; object.id = ++next; object.type = type; object.owner = 1; object.kind = kind;
            setup.production->planets[at(name)].objects.push_back(object);
        };
        const auto place = [&](const std::string_view name, const bool placed) {
            gc::ProductionOffer row; row.type = marked; row.initially_placed = placed;
            setup.production->planets[at(name)].offers.push_back(row);
        };
        setup.control->planets[at("Higher")].starbase.level = 2;
        setup.control->state[at("Foreign")].target_player = 2;
        build("Yards", yard); build("Yards", yard); build("Yards", dock);
        // The same factories in another order, a structure that no type counts, and a unit of a counted type.
        build("Mirror", dock); build("Mirror", yard); build("Mirror", marked); build("Mirror", yard, gc::ProductionKind::unit); build("Mirror", yard);
        build("Docks", dock); build("Docks", dock);
        place("Placed", true); place("Unplaced", false);

        const auto made = [&](const bool share) {
            auto result = cp::complete_production(prepared, plan.value(), setup, share);
            if (!result) throw std::runtime_error("shared offers fixture: " + eawr::core::format_diagnostic(result.error()));
            eawr::core::LoadNoteCollector collector; collector.merge(prepared.load_buffer);
            return std::pair{std::move(result).value(), eawr::core::load_notes_json(collector.snapshot())};
        };
        const auto [alone, alone_notes] = made(false);
        const auto [shared, shared_notes] = made(true);
        expect(alone == shared, "a start with shared offer tables has the rows of one that works every planet out");
        expect(alone_notes == shared_notes && alone_notes.find("Tech_Level") != std::string::npos, "both starts report the same load notes");
        const std::map<std::string, std::string> table_of{{"Twin", "Plain"}, {"Unplaced", "Plain"}, {"Mirror", "Yards"}};
        const auto group = [&](const std::string& name) { const auto same = table_of.find(name); return same == table_of.end() ? name : same->second; };
        for (const auto& left : names) for (const auto& right : names) {
            if (left >= right) continue;
            const auto& a = shared.planets[at(left)].offers; const auto& b = shared.planets[at(right)].offers;
            expect(a.size() == 5 && a.shares_storage_with(b) == (group(left) == group(right)), left + " and " + right + ": share a table exactly when their inputs are equal");
            expect(!alone.planets[at(left)].offers.shares_storage_with(alone.planets[at(right)].offers), "the start to compare with shares nothing");
        }
        // Every difference shows in the rows, so sharing one of these tables by mistake would not pass the comparison above.
        for (const auto* name : {"Higher", "Foreign", "Yards", "Named", "Placed", "Docks"})
            expect(alone.planets[at(name)].offers != alone.planets[at("Plain")].offers, std::string(name) + ": its input changes a row");

        auto priced = setup; priced.production = shared;
        const auto basis = [&](const bool share) {
            auto result = cp::income_offers(prepared, plan.value(), priced, share);
            if (!result) throw std::runtime_error("shared income fixture: " + eawr::core::format_diagnostic(result.error()));
            return std::move(result).value();
        };
        const auto income = basis(false);
        expect(income.size() == names.size() * 5 && income == basis(true), "the income rows of equal planets are those of each planet worked out");
        // The same inputs but other types: the rows are not those of the first planet.
        priced.production->planets[at("Twin")].offers.mutable_rows().erase(priced.production->planets[at("Twin")].offers.mutable_rows().begin());
        const auto shorter = basis(false);
        expect(shorter.size() == income.size() - 1 && shorter == basis(true), "a planet that lists other types has its own income rows");
        const auto refusal = [&](const bool share) {
            auto broken = priced; broken.production->planets.back().planet = std::numeric_limits<gc::PlanetId>::max();
            const auto rows = cp::complete_production(prepared, plan.value(), broken, share);
            const auto money = cp::income_offers(prepared, plan.value(), broken, share);
            return (rows ? std::string("rows") : rows.error().message) + "|" + (money ? std::string("income") : money.error().message);
        };
        expect(refusal(true) == refusal(false) && refusal(true).find("rows") == std::string::npos && refusal(true).find("income") == std::string::npos,
            "an unbound planet is refused as before");

        // The passes after it keep equal tables shared, and close an omitted template as writing every row did.
        auto passed = shared; auto written = alone;
        eawr::core::LoadNoteBuffer buffer;
        cp::normalize_campaign_offers(passed, buffer, "Ten"); cp::close_omitted_offers(passed, {hull});
        for (auto& planet : written.planets) for (auto& row : planet.offers.mutable_rows()) if (row.type == hull) row.direct_build_allowed = false;
        expect(passed == written && passed != shared, "an omitted template is closed on every planet");
        expect(passed.planets[at("Plain")].offers.shares_storage_with(passed.planets[at("Twin")].offers)
            && !passed.planets[at("Plain")].offers.shares_storage_with(passed.planets[at("Yards")].offers), "the closed tables are shared like before");
        cp::close_omitted_offers(passed, {99});
        expect(passed == written, "a template without an offer changes nothing");
        // The offer bound cuts one planet of a shared table and leaves the others.
        auto cut = shared; cp::normalize_campaign_offers(cut, buffer, "Ten", 7);
        std::vector<std::size_t> kept; for (const auto& planet : cut.planets) kept.push_back(planet.offers.size());
        expect(kept.size() == 10 && kept[0] == 5 && kept[1] == 2 && kept[2] == 0 && cut.planets[0].offers == shared.planets[0].offers,
            "a cut offer table does not cut the planets that shared it");
    }
    eawr::testing::remove_temp_directory(root);
}

// The galaxy preview's start owners (campaign_start_owners, read from the campaign data alone) against the owners the
// campaign's real setup places, for every listed campaign of the installed game.
void installed_start_owners() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: campaign start owners require EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto filesystem = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    std::vector<std::string> originals;
    for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    std::size_t compared = 0, planets = 0, held = 0;
    std::chrono::milliseconds slowest{}; // the preview's cost on opening a campaign
    for (const auto& source : data.campaigns) {
        if (!source.is_listed.value_or(true) || source.tutorial.value_or(false)) continue;
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool local = faction.name == source.starting_active_player;
            const bool multiplayer = source.is_multiplayer.value_or(false);
            if (local && !multiplayer) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
        }
        for (const auto& original : originals) options.types.push_back({options.types.size() + 1, original});
        if (source.is_multiplayer.value_or(false)) {
            options.mode = cp::CampaignSetupMode::multiplayer;
            options.solo_reference_human.reset();
            unsigned humans{};
            for (auto& seat : options.seats) {
                const auto* faction = data.faction(options.players[seat.player - 1].faction);
                const bool human = faction && faction->is_playable.value_or(false) && humans < 2;
                if (human) ++humans;
                seat.kind = human ? gc::SeatKind::human : gc::SeatKind::ai;
                seat.human_side_id = human ? seat.player : 0;
            }
            options.custom = cp::CampaignCustomOptions{12000, 1, 5, false};
        }
        auto plan = cp::plan_live_campaign_setup(filesystem, data, types, source.name, options, "Normal_Default");
        if (!plan) throw std::runtime_error(source.name + ": " + eawr::core::format_diagnostic(plan.error()));
        auto services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, types, plan.value(), "Normal_Default");
        if (!services) throw std::runtime_error(source.name + ": " + eawr::core::format_diagnostic(services.error()));
        auto created = cp::CampaignRoot::create(plan.value(), services.value());
        if (!created) throw std::runtime_error(source.name + ": " + eawr::core::format_diagnostic(created.error()));
        const auto& setup = created.value().game()->galaxy().setup();
        const auto before = std::chrono::steady_clock::now();
        const auto expected = cp::campaign_start_owners(data, catalog.catalog, source);
        slowest = std::max(slowest, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before));
        expect(expected.size() == source.planets.size(), "one start owner per campaign planet");
        std::map<std::string, std::string> placed;
        for (const auto& location : plan.value().locations()) {
            if (!location.planet) continue;
            for (const auto& planet : setup.planets) {
                if (planet.id != location.planet->id) continue;
                const auto& player = options.players[planet.owner - 1];
                const auto* faction = data.faction(player.faction);
                placed[lower(location.original_type)] =
                    faction && !faction->is_neutral.value_or(false) ? lower(faction->name) : std::string{};
            }
        }
        for (std::size_t i = 0; i < source.planets.size(); ++i) {
            const auto at = placed.find(lower(source.planets[i]));
            if (at == placed.end()) { expect(!data.planet(source.planets[i]), source.name + " " + source.planets[i]
                + ": planet is not in the setup"); continue; }
            expect(at->second == lower(expected[i]), source.name + " " + source.planets[i] + ": preview owner '"
                + expected[i] + "', placed owner '" + at->second + "'");
            ++planets;
            if (!at->second.empty()) ++held;
        }
        ++compared;
    }
    expect(compared > 0 && held > 0, "installed campaigns place held planets");
    std::cout << "start owners: " << compared << " campaigns, " << planets << " planets, " << held << " held, slowest preview owners "
        << slowest.count() << " ms\n";
}

void installed_origin_starbases() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: Origin starbases require EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto fs = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto catalog = eawr::data::load_catalog(*fs, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(*fs, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    namespace ui = eawr::presentation::ui;
    // The preview's campaign setup screen supplies these same listing/variant facts.
    std::vector<ui::CampaignFacts> facts;
    for (const auto& source : data.campaigns) {
        ui::CampaignFacts entry;
        entry.name = source.name; entry.campaign_set = source.campaign_set;
        entry.faction = source.starting_active_player; entry.title = source.text_id;
        entry.sort_order = source.sort_order.value_or(1000);
        entry.listed = source.is_listed.value_or(true);
        entry.multiplayer = source.is_multiplayer.value_or(false);
        entry.tutorial = source.tutorial.value_or(false);
        facts.push_back(std::move(entry));
    }
    std::vector<ui::FactionFacts> factions;
    for (const auto& source : data.factions)
        factions.push_back({source.name, source.name, source.is_playable.value_or(false),
            source.displayed_tech_level_adjustment.value_or(0)});
    ui::CampaignSetupModel menu(std::move(facts), std::move(factions));
    bool mixed_surface_seen = false;
    for (const auto* name : {"Sandbox_Origin_Rebel", "Sandbox_Origin_Empire"}) {
        const auto* source = data.campaign(name);
        if (!source) throw std::runtime_error("missing stock Origin campaign");
        std::optional<std::size_t> row;
        for (std::size_t i = 0; i < menu.rows().size(); ++i)
            if (menu.campaigns()[menu.rows()[i].campaign].campaign_set == source->campaign_set) row = i;
        expect(row.has_value(), "Origin appears in the preview campaign setup list");
        menu.select_row(row);
        for (std::size_t i = 0; i < menu.factions().size(); ++i)
            if (menu.factions()[i].name == source->starting_active_player) menu.select_faction(i);
        const auto request = menu.start_request();
        expect(request && request->campaign == name, "listed Origin faction produces the campaign launch request");
        if (!request) throw std::runtime_error("Origin campaign is unreachable from the menu model");
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool human = faction.name == source->starting_active_player;
            if (human) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
        }
        std::vector<std::string> names;
        for (const auto& type : types.types) names.push_back(type.name);
        std::sort(names.begin(), names.end());
        for (const auto& type : names) options.types.push_back({options.types.size() + 1, type});
        auto result = eawr::platform::PreparedLiveCampaign::create(fs, catalog.catalog, data,
            types, request->campaign, options, "Normal_Default");
        if (!result) throw std::runtime_error(std::string(name) + ": " + eawr::core::format_diagnostic(result.error()));
        auto prepared = std::move(result).value();
        // Exercise the same installed campaign through both startup schedules.
        // This compares the complete campaign state, not only the setup layout.
        // A live tag trace keeps startup on the serial path, which gives the reference schedule.
        std::optional<eawr::data::tag_trace::Recording> recording; recording.emplace();
        auto serial = eawr::platform::PreparedLiveCampaign::create(fs, catalog.catalog, data,
            types, request->campaign, options, "Normal_Default");
        (void)recording->finish(); recording.reset();
        if (!serial) throw std::runtime_error(eawr::core::format_diagnostic(serial.error()));
        expect(eawr::platform::AgreedCampaignAccess::session(*prepared).state_sha256()
                == eawr::platform::AgreedCampaignAccess::session(*serial.value()).state_sha256(),
            "serial and overlapped campaign startup have identical game-state hashes");
        const auto overlap_notes = eawr::platform::AgreedCampaignAccess::load_notes(*prepared);
        const auto serial_notes = eawr::platform::AgreedCampaignAccess::load_notes(*serial.value());
        expect(overlap_notes.size() == serial_notes.size(), "serial and overlapped load-note counts agree");
        for (std::size_t i = 0; i < std::min(overlap_notes.size(), serial_notes.size()); ++i) {
            const auto& a = overlap_notes[i]; const auto& b = serial_notes[i];
            expect(a.code == b.code && a.file == b.file && a.line == b.line && a.object == b.object
                    && a.tag == b.tag && a.authored_value == b.authored_value && a.message == b.message
                    && a.classification == b.classification && a.layer == b.layer && a.action == b.action
                    && a.effective_value == b.effective_value && a.retail == b.retail && a.phase == b.phase
                    && a.diagnostic_code == b.diagnostic_code,
                "serial and overlapped load notes retain their order and contents");
        }
        const auto& plan = prepared->plan(); const auto& setup = prepared->layout();
        for (const auto& planet : setup.control->planets) if (!planet.landed.empty())
            mixed_surface_seen |= std::any_of(planet.landed.begin(), planet.landed.end(),
                [&](const auto& force) { return force.owner != planet.landed.front().owner; });
        std::map<gc::PlanetId, cp::StartingForceRequest> last;
        std::size_t duplicates{};
        for (const auto& force : plan.forces()) {
            const auto* type = plan.original_type(force.type);
            if (!type || std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_STAR_BASE") == type->behavior.end()) continue;
            duplicates += last.contains(force.planet) ? 1U : 0U;
            last[force.planet] = force;
        }
        expect(duplicates == (source->starting_active_player == "Rebel" ? 2U : 6U),
            "installed Origin retains every authored duplicate station");
        for (const auto& [planet, force] : last) {
            const auto control = std::find_if(setup.control->planets.begin(), setup.control->planets.end(),
                [&](const auto& entry) { return entry.planet == planet; });
            const auto production = std::find_if(setup.production->planets.begin(), setup.production->planets.end(),
                [&](const auto& entry) { return entry.planet == planet; });
            const auto level = static_cast<std::uint32_t>(*plan.original_type(force.type)->base_level);
            expect(control != setup.control->planets.end() && control->starbase == gc::ControlBase{force.owner, level}
                && production != setup.production->planets.end() && production->starbase_type == force.type
                && production->starbase_owner == force.owner && production->space_level == level,
                "installed station type, level and owner match the last authored record");
        }
        for (const auto* planet_name : {"Bothawui", "Mandalore"}) {
            const auto location = std::find_if(plan.locations().begin(), plan.locations().end(),
                [&](const auto& entry) { return entry.original_type == planet_name; });
            if (location == plan.locations().end() || !location->planet) throw std::runtime_error("missing Origin test planet");
            const auto& force = last.at(location->planet->id);
            expect(force.original_type == "Underworld_Star_Base_2", "Bothawui and Mandalore resolve to the authored Underworld station");
            const auto surface = std::find_if(setup.control->planets.begin(), setup.control->planets.end(),
                [&](const auto& entry) { return entry.planet == location->planet->id; });
            const auto index = static_cast<std::size_t>(surface - setup.control->planets.begin());
            expect(surface != setup.control->planets.end() && !surface->landed.empty(), "Origin test planet has authored surface forces");
            const auto ground = surface->ground_base.level ? surface->ground_base.owner : surface->landed.front().owner;
            expect(setup.control->state[index].controller == ground, "WGS-186 Origin initial controller follows ground base then first transport");
            std::cout << name << ' ' << planet_name << " station=" << force.original_type << " owner=" << force.owner << '\n';
        }
        std::string baseline;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto world = gc::GalacticSession::create(setup).value();
            const auto stepped = world.step(executor).value();
            const auto snapshot = world.snapshot();
            for (std::size_t i = 0; i < snapshot->control()->planets.size(); ++i) {
                const auto& surface = snapshot->control()->planets[i];
                if (surface.landed.empty()) continue;
                const auto owner = surface.ground_base.level ? surface.ground_base.owner : surface.landed.front().owner;
                expect(snapshot->control()->state[i].controller == owner
                    && snapshot->production()->planets[i].ground_occupier == owner,
                    "WGS-186 installed Origin controller and production ground occupation retain authored precedence");
            }
            if (baseline.empty()) baseline = stepped.state_hash.get();
            else expect(stepped.state_hash.get() == baseline, "Origin startup and continuation equal on 1/2/4/8 workers");
        }
        eawr::platform::LiveGameSession::Options live_options;
        live_options.workers = 2; live_options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
        auto live = eawr::platform::LiveGameSession::start(std::move(prepared), live_options).value();
        live->advance_to(1);
        expect(live->wait_for(1, std::chrono::seconds(20)), "Origin menu launch creates and advances a live campaign");
        live->stop();
        std::cout << "origin-live " << name << " duplicates=" << duplicates << " menu-listed=yes parity=1/2/4/8\n";
    }
    expect(mixed_surface_seen, "installed Origin startup retains authored mixed surface owners");
}
void installed_starting_levels(const bool accepted_route = false) {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: starting technology requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto fs = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto catalog = eawr::data::load_catalog(*fs, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(*fs, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    const auto directory = std::filesystem::temp_directory_path() / ("starting-tech-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::size_t cases{}, live_cases{};
    for (const auto& source : data.campaigns) {
        if (!source.is_listed.value_or(true) || source.is_multiplayer.value_or(false) || source.tutorial.value_or(false)) continue;
        const bool equal_footing = source.name == "Sandbox_Equal_Footing_Underworld"
            || source.name == "Sandbox_Equal_Footing_Rebel" || source.name == "Sandbox_Equal_Footing_Empire";
        if (accepted_route && !equal_footing && source.name != "Sandbox_Rim_Worlds_Empire") continue;
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool human = faction.name == source.starting_active_player;
            if (human) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
        }
        for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
        const auto human_credits = std::find_if(source.starting_credits.begin(), source.starting_credits.end(),
            [&](const auto& row) { return row.faction == source.starting_active_player; });
        if (human_credits == source.starting_credits.end()) throw std::runtime_error("missing authored test credits");
        for (const std::int64_t level : {1, 2, 3, 4, 5}) {
            if (accepted_route && level != 5) continue;
            options.custom = cp::CampaignCustomOptions{human_credits->value, level, 5, true};
            if (accepted_route) {
                namespace ui = eawr::presentation::ui;
                // The menu's selected faction variant, real option edits and Accept
                // produce the request passed to the live campaign launcher.
                ui::CampaignFacts facts; facts.name = source.name; facts.campaign_set = source.campaign_set;
                facts.faction = source.starting_active_player; facts.starting_credits = human_credits->value;
                facts.supports_custom_settings = source.supports_custom_settings.value_or(true);
                facts.minimum_custom_tech = source.minimum_custom_tech.value_or(1);
                facts.maximum_custom_tech = source.maximum_custom_tech.value_or(5);
                for (const auto& row : source.starting_tech_levels) if (row.faction == facts.faction) { facts.starting_tech = row.value; break; }
                for (const auto& row : source.max_tech_levels) if (row.faction == facts.faction) { facts.maximum_tech = row.value; break; }
                std::vector<ui::FactionFacts> choices;
                for (const auto& row : data.factions) choices.push_back({row.name, row.name,
                    row.is_playable.value_or(false), row.displayed_tech_level_adjustment.value_or(0)});
                ui::CampaignSetupModel menu({facts}, std::move(choices), {false, true});
                menu.select_row(0);
                for (std::size_t i = 0; i < menu.factions().size(); ++i)
                    if (menu.factions()[i].name == facts.faction) menu.select_faction(i);
                expect(menu.open_options() && menu.select_maximum_tech(5) && menu.select_starting_tech(5), "menu selects level five");
                menu.close_options(true);
                const auto request = menu.start_request();
                expect(request && request->campaign == source.name && request->economy, "accepted menu request retains faction variant and options");
                if (!request || !request->economy) throw std::runtime_error("accepted menu request missing economy");
                options.custom = cp::CampaignCustomOptions{request->economy->credits,
                    request->economy->starting_tech, request->economy->maximum_tech, true};
            }
            const auto checked = [&]<class T>(eawr::core::Result<T> result) -> T {
                if (!result) throw std::runtime_error(source.name + " level=" + std::to_string(level) + ": "
                    + eawr::core::format_diagnostic(result.error()));
                return std::move(result).value();
            };
            auto planned = checked(cp::plan_live_campaign_setup(*fs, data, types, source.name, options, "Normal_Default"));
            for (std::size_t i = 0; i < options.players.size(); ++i) {
                const auto* faction = data.faction(options.players[i].faction);
                const auto adjustment = faction->displayed_tech_level_adjustment.value_or(0) != 0 ? 1 : 0;
                expect(planned.tech()[i].requested_current == level - adjustment
                    && planned.tech()[i].requested_maximum == 5 - adjustment,
                    "all stock plans map the selected level through each human/AI faction");
            }
            ++cases;
            // Retain all 90 tech-plan mappings and exercise live creation in
            // every Equal Footing faction variant. Origin duplicate stations
            // have their own focused installed_origin_starbases coverage.
            if (!equal_footing && !accepted_route) continue;
            auto services = checked(cp::prepare_live_campaign_services(*fs, catalog.catalog, data, types, planned, "Normal_Default"));
            auto campaign = checked(cp::CampaignRoot::create(planned, services));
            const auto& setup = campaign.game()->galaxy().setup();
            if (accepted_route) {
                auto low_options = options; low_options.custom->starting_tech = 1;
                auto prepared = checked(eawr::platform::PreparedLiveCampaign::create(fs, catalog.catalog, data,
                    types, source.name, options, "Normal_Default"));
                auto low_prepared = checked(eawr::platform::PreparedLiveCampaign::create(fs, catalog.catalog, data,
                    types, source.name, low_options, "Normal_Default"));
                const auto high_snapshot = prepared->snapshot();
                const auto low_snapshot = low_prepared->snapshot();
                expect(high_snapshot->player_economy() == campaign.game()->galaxy().snapshot()->player_economy(),
                    "prepared accepted startup preserves every canonical economy field from the independent root");
                bool available_upgrade{}, authored_gate{};
                const auto& low_accounts = low_snapshot->player_economy()->players;
                const auto local_account = std::find_if(low_accounts.begin(), low_accounts.end(),
                    [&](const auto& row) { return row.player == *options.solo_reference_human; });
                const auto& high_accounts = high_snapshot->player_economy()->players;
                const auto high_account = std::find_if(high_accounts.begin(), high_accounts.end(),
                    [&](const auto& row) { return row.player == *options.solo_reference_human; });
                bool requires_authored_gate{};
                if (local_account != low_accounts.end() && high_account != high_accounts.end())
                    for (const auto& planet : high_snapshot->production()->planets) {
                    if (planet.target_owner != local_account->player) continue;
                    for (const auto& offer : planet.offers)
                        if ((offer.kind == gc::ProductionKind::starbase || offer.kind == gc::ProductionKind::structure) && offer.affiliated
                            && !offer.initially_locked && offer.tech > local_account->current_tech
                            && offer.tech <= high_account->current_tech)
                            requires_authored_gate = true;
                }
                for (const auto& high : high_snapshot->production_offers()) {
                    if ((high.kind != gc::ProductionKind::starbase && high.kind != gc::ProductionKind::structure) || !high.current
                        || high.admission != gc::ProductionAdmission::allowed) continue;
                    const auto low_rows = low_snapshot->production_offers();
                    const auto low = std::find_if(low_rows.begin(), low_rows.end(), [&](const auto& row) {
                        return row.planet == high.planet && row.type == high.type;
                    });
                    const auto* type = planned.original_type(high.type);
                    const auto account = std::find_if(low_accounts.begin(), low_accounts.end(),
                        [&](const auto& row) { return row.player == high.player; });
                    if (low == low_rows.end() || !type || account == low_accounts.end()) continue;
                    // WGEP-147: an initially locked type has an independent unlock
                    // gate before numeric technology. This case isolates tech-only
                    // admission; the complete initial-unlock pass is checked below.
                    if (type->build_initially_locked.value_or(false)) continue;
                    const bool gated = type->tech_level.value_or(0) > account->current_tech;
                    // Strict initial unlocks can keep a zero-tech Rebel card locked
                    // at internal zero. Select a numeric tech contrast, or a card
                    // available at both levels when this interval authors no gate.
                    if (!gated && (!low->current || low->admission != gc::ProductionAdmission::allowed)) continue;
                    expect(gated ? !low->current && low->admission == gc::ProductionAdmission::tech
                        : low->current && low->admission == gc::ProductionAdmission::allowed,
                        "startup structure/upgrade follows its authored technology gate at levels one and five");
                    std::cout << "accepted-tech contrast " << source.name << " planet=" << high.planet
                        << " type=" << type->name << " tech=" << type->tech_level.value_or(0)
                        << " high=allowed low=" << (gated ? "tech" : "allowed")
                        << " admission=" << static_cast<unsigned>(low->admission) << '\n';
                    available_upgrade = true;
                    if (gated) { authored_gate = true; break; }
                }
                expect(available_upgrade, "same-seed authored startup structure/upgrade is enabled at five");
                expect(authored_gate == requires_authored_gate,
                    "tech-only denial is required wherever offered affiliated upgrades author a higher technology level");
                std::cout << "accepted-tech authored-gate " << source.name << " present=" << authored_gate << '\n';
                eawr::platform::LiveGameSession::Options live_options;
                live_options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
                auto live = checked(eawr::platform::LiveGameSession::start(std::move(prepared), live_options));
                const auto snapshot = live->frame().latest;
                expect(snapshot == high_snapshot, "live owner transfer retains the exact accepted startup publication");
                expect(snapshot && snapshot->player_economy(), "accepted startup publishes technology accounts");
                if (snapshot && snapshot->player_economy()) for (const auto& account : snapshot->player_economy()->players) {
                    const auto expected = std::find_if(setup.player_economy->players.begin(), setup.player_economy->players.end(),
                        [&](const auto& row) { return row.player == account.player; });
                    std::cout << "accepted-tech live " << source.name << " player=" << account.player
                        << " current=" << account.current_tech << " maximum=" << account.maximum_tech << '\n';
                    if (expected != setup.player_economy->players.end())
                        std::cout << "accepted-economy input/live " << source.name << " player=" << account.player
                            << " credits=" << expected->credits.raw() << '/' << account.credits.raw()
                            << " cap=" << expected->credit_cap.raw() << '/' << account.credit_cap.raw()
                            << " current=" << expected->current_tech << '/' << account.current_tech
                            << " maximum=" << expected->maximum_tech << '/' << account.maximum_tech << '\n';
                    expect(expected != setup.player_economy->players.end() && account.current_tech == expected->current_tech
                        && account.maximum_tech == expected->maximum_tech, "accepted current/max technology survives the actual launch path");
                }
                live->stop();
            }
            for (std::size_t i = 0; i < options.players.size(); ++i) {
                const auto* faction = data.faction(options.players[i].faction);
                const auto expected = level - (faction->displayed_tech_level_adjustment.value_or(0) != 0 ? 1 : 0);
                expect(setup.player_economy->players[i].current_tech == expected
                    && setup.player_economy->players[i].maximum_tech == 5 - (faction->displayed_tech_level_adjustment.value_or(0) != 0 ? 1 : 0),
                    "every stock family/faction receives custom start/max tech including AI");
                const auto& player = setup.production->players[i];
                for (const auto& type : setup.production->technology_types) {
                    const bool eligible = type.initially_locked && type.slicer_unlockable && type.tech < expected
                        && std::binary_search(type.affiliated_players.begin(), type.affiliated_players.end(), player.player);
                    expect(std::binary_search(player.unlocked.begin(), player.unlocked.end(), type.type) == eligible,
                        "stock creation uses the complete faction-affiliated strict initial unlock pass");
                }
            }
            // Every level and faction restores with all worker counts.
            {
                const auto ids = eawr::checkpoint::game_identities(setup);
                const auto saved = eawr::checkpoint::save_game_checkpoint(*campaign.game(), ids).value();
                std::string baseline;
                for (const auto workers : {1U, 2U, 4U, 8U}) {
                    const eawr::platform::ThreadWorkerAdapter executor(workers);
                    auto loaded = eawr::checkpoint::load_game_checkpoint(saved, ids, {}, executor).value();
                    expect(loaded.session.galaxy().setup().production == setup.production
                        && loaded.session.galaxy().setup().player_economy == setup.player_economy, "stock custom tech/unlocks save/load");
                    const auto hash = loaded.session.step(executor).value().state_hash.get();
                    if (baseline.empty()) baseline = hash; else expect(hash == baseline, "stock custom creation 1/2/4/8 equality");
                }
            }
            if (source.name == "Sandbox_Equal_Footing_Empire") {
                // Session-free read, then fresh preparation from the saved metadata: the menu path.
                auto prepared = eawr::platform::PreparedLiveCampaign::create(fs, catalog.catalog, data,
                    types, source.name, options, "Normal_Default").value();
                eawr::platform::LiveGameSession::Options live_options;
                live_options.workers = 2; live_options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
                live_options.saves.directory = directory.string();
                auto live = eawr::platform::LiveGameSession::start(std::move(prepared), live_options).value();
                eawr::platform::LiveSaveRequest request; request.seat = {*options.solo_reference_human}; request.name = "level" + std::to_string(level);
                const auto token = live->request_save(request); live->advance_to(1);
                expect(live->wait_for(1, std::chrono::seconds(20)) && live->wait_save(token, std::chrono::seconds(20)), "custom stock save completes");
                const auto saved_bytes = eawr::platform::save_detail::read(directory.string(), request.name).value();
                const auto checkpoint = eawr::checkpoint::parse_checkpoint(saved_bytes).value();
                const auto* ai_section = checkpoint.find(eawr::checkpoint::SectionId::galactic_ai);
                if (!ai_section) throw std::runtime_error("default campaign save missing galactic AI section");
                const auto saved_ai = cp::decode_galactic_ai_save(ai_section->bytes).value();
                expect(!saved_ai.state, accepted_route
                    ? "accepted menu launch does not install native galactic AI by default"
                    : "fresh campaign does not install native galactic AI by default");
                const auto slot = eawr::platform::read_save_slot(directory.string(), request.name).value();
                expect(!slot.diagnostic && slot.campaign && slot.campaign->custom == options.custom, "menu listing retains accepted startup values");
                auto fresh_options = options; fresh_options.custom = slot.campaign->custom;
                auto fresh = eawr::platform::PreparedLiveCampaign::create(fs, catalog.catalog, data, types,
                    slot.campaign->campaign, fresh_options, slot.campaign->difficulty).value();
                auto owner = eawr::platform::LiveGameSession::start(std::move(fresh), live_options).value();
                auto restored = owner->prepare_load(request.name).value();
                auto running = live->prepare_load(request.name).value();
                expect(restored->state_sha256() == running->state_sha256(), "main-menu custom restore matches in-campaign restore without weakening identity");
                owner->stop(); live->stop();
            }
            ++live_cases;
            std::cout << "starting-tech " << source.name << " level=" << level << '\n';
        }
    }
    expect(cases == (accepted_route ? 4U : 90U), "all selected stock faction/family plans");
    expect(live_cases == (accepted_route ? 4U : 15U), "all selected stock faction variants create and restore");
    if (std::filesystem::exists(directory)) {
        for (const auto& file : std::filesystem::directory_iterator(directory)) std::filesystem::remove(file.path());
        std::filesystem::remove(directory);
    }
}
// Retail rig observation (Sandbox Equal Footing, human Empire then Rebel, first campaign day): what the local
// observer knows of planets it has not scouted. Empire (default mask 0) learns no foreign owner and no fleet;
// Rebel (default mask 17) learns owner and fleet presence of every discovered planet. Planets outside the
// discovery reach stay undiscovered for both (WGUI-04/05/06/12/38).
void installed_unscouted_intel() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: stock live campaign requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}}) {
        auto mount = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
        if (!mount) throw std::runtime_error(eawr::core::format_diagnostic(mount.error()));
        mounts.push_back(std::move(mount).value().mount);
    }
    const auto filesystem_owner = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto& filesystem = *filesystem_owner;
    const auto catalog = eawr::data::load_catalog(filesystem, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(filesystem, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    for (const bool empire : {true, false}) {
        const std::string name = empire ? "Sandbox_Equal_Footing_Empire" : "Sandbox_Equal_Footing_Rebel";
        const auto* source = data.campaign(name); expect(source != nullptr, "stock family exists"); if (!source) continue;
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool local = faction.name == source->starting_active_player;
            if (local) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
        }
        std::vector<std::string> originals;
        for (const auto& type : types.types) originals.push_back(type.name);
        std::sort(originals.begin(), originals.end());
        for (const auto& original : originals) options.types.push_back({options.types.size() + 1, original});
        auto planned = cp::plan_live_campaign_setup(filesystem, data, types, name, options, "Normal_Default");
        if (!planned) throw std::runtime_error(eawr::core::format_diagnostic(planned.error()));
        auto services = cp::prepare_live_campaign_services(filesystem, catalog.catalog, data, types, planned.value(), "Normal_Default");
        if (!services) throw std::runtime_error(eawr::core::format_diagnostic(services.error()));
        auto created = cp::CampaignRoot::create(planned.value(), services.value());
        if (!created) throw std::runtime_error(eawr::core::format_diagnostic(created.error()));
        auto campaign = std::move(created).value();
        auto session = gc::GalacticSession::create(campaign.game()->galaxy().setup());
        if (!session) throw std::runtime_error(eawr::core::format_diagnostic(session.error()));
        auto galaxy = std::move(session).value();
        const eawr::platform::ThreadWorkerAdapter executor(1);
        auto step = galaxy.step(executor); // the first service pass runs discovery
        if (!step) throw std::runtime_error(eawr::core::format_diagnostic(step.error()));
        const auto snapshot = galaxy.snapshot();
        const auto local = *options.solo_reference_human;
        const auto by_name = [&](const char* planet) -> const gc::ObservedPlanet* {
            const auto row = std::find_if(planned.value().locations().begin(), planned.value().locations().end(),
                [&](const auto& value) { return value.original_type == planet; });
            if (row == planned.value().locations().end() || !row->planet) return nullptr;
            for (const auto& view : snapshot->observations())
                if (view.player == local && view.planet == row->planet->id) return &view;
            return nullptr;
        };
        const auto owner_of = [&](const gc::ObservedPlanet& view) -> std::optional<gc::PlayerId> {
            for (const auto& planet : campaign.game()->galaxy().setup().planets)
                if (planet.id == view.planet) return planet.owner ? std::optional<gc::PlayerId>(planet.owner) : std::nullopt; // none is empty (#6985)
            return std::optional<gc::PlayerId>{};
        };
        const std::string label = empire ? "Empire: " : "Rebel: ";
        for (const char* wireframe : empire
            ? std::initializer_list<const char*>{"Thyferra", "AlzocIII", "Hoth", "Mustafar", "Shola", "Hypori", "Ryloth", "Bonadan"}
            : std::initializer_list<const char*>{"Coruscant", "Byss", "Alderaan", "Corulag", "Kuat", "Abregado_Rae", "Fresia"}) {
            const auto* view = by_name(wireframe);
            expect(view && !view->discovered, label + wireframe + " is outside the first-day discovery reach (retail wireframe)");
        }
        std::size_t scouted_foreign = 0;
        for (const auto& view : snapshot->observations()) {
            if (view.player != local || !view.discovered) continue;
            const auto owner = owner_of(view);
            if (owner == local) continue;
            ++scouted_foreign;
            if (empire)
                expect(!view.knowledge.ownership && !view.knowledge.fleet_presence && !view.known_owner,
                    "Empire's default intelligence shows a discovered foreign planet with no owner and no fleet");
            else
                expect(view.knowledge.ownership && view.knowledge.fleet_presence && view.known_owner == owner,
                    "Rebel's default intelligence shows owner and fleet presence of every discovered planet");
        }
        expect(scouted_foreign >= 10, label + "discovery reaches foreign planets beyond the owned ones");
        if (empire) {
            for (const char* planet : {"Jabiim", "Carida", "Fondor", "Muunilinst", "Dagobah", "NalHutta"}) {
                const auto* view = by_name(planet);
                expect(view && view->discovered, std::string("Empire: ") + planet + " is textured but unowned in the retail capture");
            }
        } else {
            for (const char* planet : {"Anaxes", "AetenII", "Wayland"}) {
                const auto* view = by_name(planet);
                expect(view && view->discovered && view->known_owner && owner_of(*view) != local,
                    std::string("Rebel: ") + planet + " shows its Empire owner in the retail capture");
            }
        }
        if (empire) {
            // Growth over time (owner retail game, day 13: Naboo and Nal Hutta owner-coloured, Tatooine, Bothawui and
            // Dagobah still neutral; rig timeline, human Empire, no player action: Jabiim turned owner-coloured on
            // day 6 and two more planets on days 8 and 11). Stock starts every AI planet beside the Empire with a
            // level-2 starbase and the Empire's Minimum_Visible_Base_Level is 3 (Rebel and Underworld 1), so the AI's
            // base upgrades are what reveal ownership to the Empire: WGUI-11/12. Step one planet's levels 0..5.
            const auto& observer = *campaign.game()->galaxy().setup().observer;
            const auto player = std::find_if(observer.players.begin(), observer.players.end(),
                [&](const auto& row) { return row.player == local; });
            expect(player != observer.players.end() && player->minimum_visible_base_level == 3, "Empire's authored visibility threshold is 3");
            const std::int64_t threshold = player->minimum_visible_base_level;
            for (const char* stock_planet : {"Jabiim", "Fondor", "Bothawui", "Tatooine", "Naboo", "NalHutta", "Dagobah", "Carida"}) {
                const auto row = std::find_if(planned.value().locations().begin(), planned.value().locations().end(),
                    [&](const auto& value) { return value.original_type == stock_planet; });
                expect(row != planned.value().locations().end() && row->planet, std::string(stock_planet) + " is a stock planet");
                if (row == planned.value().locations().end() || !row->planet) continue;
                const auto planet = std::find_if(observer.planets.begin(), observer.planets.end(),
                    [&](const auto& value) { return value.planet == row->planet->id; });
                expect(planet != observer.planets.end(), std::string(stock_planet) + " has an observer row");
                if (planet == observer.planets.end()) continue;
                std::cout << "growth " << stock_planet << " start space_level=" << planet->space_level
                          << " ground_level=" << planet->ground_level << " owner=" << planet->target_owner << '\n';
                expect(std::max(planet->space_level, planet->ground_level) < threshold,
                    std::string(stock_planet) + " starts below the Empire's visibility threshold, so its owner is unknown");
                std::string line = std::string("growth ") + stock_planet + " steps:";
                for (std::int64_t level = 0; level <= 5; ++level) {
                    for (const bool space : {true, false}) {
                        auto grown = *planet; (space ? grown.space_level : grown.ground_level) = level;
                        (space ? grown.ground_level : grown.space_level) = 0;
                        if (space) grown.space_owner = grown.target_owner; else grown.ground_owner = grown.target_owner;
                        gc::IntelligenceContext context;
                        context.observer = local; context.local_player = observer.solo_reference_human;
                        context.allegiance = grown.allegiance; context.target_owner = grown.target_owner;
                        context.space_owner = grown.space_owner; context.ground_owner = grown.ground_owner;
                        context.space_stealth = grown.space_stealth; context.ground_stealth = grown.ground_stealth;
                        context.space_level = grown.space_level; context.ground_level = grown.ground_level;
                        context.minimum_visible_level = threshold; context.mask = player->default_intelligence;
                        const auto knowledge = gc::planet_knowledge(context);
                        const bool revealed = knowledge.ownership;
                        // A stealth base hides its level whatever it is (WGUI-10): Dagobah's ground base never reveals.
                        const bool stealth = space ? planet->space_stealth : planet->ground_stealth;
                        expect(revealed == (level >= threshold && !stealth), std::string(stock_planet) + (space ? " starbase" : " ground base")
                            + " level " + std::to_string(level) + ": the owner is known exactly from the threshold");
                        if (space) line += " " + std::to_string(level) + (revealed ? "=owner" : "=grey");
                    }
                }
                std::cout << line << '\n';
            }

            // Owner capture 2026-10-16 (day 15, Aeten 2): an Empire-owned planet with a Rebel fleet in orbit listed the
            // fleet as three count-only cells in our tooltip, where retail shows the ship icons. The owner mask of an
            // owned planet must keep the fleet's contents known while a hostile fleet sits there (WGUI-28/29/73).
            auto hostile_setup = campaign.game()->galaxy().setup();
            const auto own_planet = std::find_if(hostile_setup.planets.begin(), hostile_setup.planets.end(),
                [&](const auto& row) { return row.owner == local; });
            auto hostile = std::find_if(hostile_setup.fleets.begin(), hostile_setup.fleets.end(),
                [&](const auto& row) { return row.owner != local && !row.members.empty(); });
            expect(own_planet != hostile_setup.planets.end() && hostile != hostile_setup.fleets.end(),
                "Empire campaign has an own planet and a foreign fleet to stage");
            if (own_planet != hostile_setup.planets.end() && hostile != hostile_setup.fleets.end()) {
                const auto target = own_planet->id;
                hostile->orbit = target; hostile->orbit_slot = 0; hostile->motion.transit.reset();
                auto staged = gc::GalacticSession::create(hostile_setup);
                if (!staged) throw std::runtime_error(eawr::core::format_diagnostic(staged.error()));
                auto world = std::move(staged).value();
                for (int tick = 0; tick < 6; ++tick) {
                    auto stepped = world.step(executor);
                    if (!stepped) throw std::runtime_error(eawr::core::format_diagnostic(stepped.error()));
                    const auto view_snapshot = world.snapshot();
                    for (const auto& view : view_snapshot->observations()) {
                        if (view.player != local || view.planet != target) continue;
                        // The viewer supplies a display trait for every type (hero class) through the live helper.
                        struct Row { bool hero{}, named_hero{}, force_sensitive{}; std::optional<float> damage; };
                        std::map<std::string, Row> art;
                        std::map<gc::TypeId, std::string> type_names;
                        for (const auto& fleet : view_snapshot->fleets())
                            for (const auto& member : fleet.members) {
                                type_names.emplace(member.type, "type" + std::to_string(member.type));
                                art.emplace("type" + std::to_string(member.type), Row{});
                            }
                        const auto traits = eawr::viewer::galactic::live_fleet_display_traits(type_names, art);
                        // The viewer passes the planets the seat currently sees; without that list no card is published.
                        std::vector<gc::FleetDisplayVisibility> sight;
                        for (const auto& row : view_snapshot->observations())
                            if (row.player == local) sight.push_back({row.planet, true});
                        const auto cards = gc::observed_fleets(*view_snapshot, observer.solo_reference_human, traits, 8, sight);
                        std::size_t typed = 0, groups = 0;
                        for (const auto& card : cards.cards) {
                            if (card.planet != target || card.local) continue;
                            for (const auto& group : card.groups) { ++groups; typed += group.type ? 1U : 0U; }
                        }
                        std::cout << "hostile tick " << tick << " ownership=" << view.knowledge.ownership
                                  << " contents=" << view.knowledge.fleet_contents << " count=" << view.knowledge.fleet_count
                                  << " known_owner=" << view.known_owner.value_or(0) << " typed_groups=" << typed << '/' << groups << '\n';
                        expect(view.knowledge.fleet_contents && groups > 0 && typed == groups,
                            "an own planet lists the typed groups of a hostile fleet in its orbit");
                    }
                }
            }
            // Korriban (owner capture 2026-10-16: Empire fleet in orbit, space battle imminent, enemy fleet hidden).
            // An own fleet in orbit makes the owner known (WGUI-12) but reveals neither the foreign fleet nor the
            // starbase level; only an active probe does (WGUI-25: stock Probe_Droid_System_Spy, Ground_Activated, 60 s,
            // despawns, bases, fleet count/contents, ground, structures, political control; no income, no stealth).
            const auto korriban_row = std::find_if(planned.value().locations().begin(), planned.value().locations().end(),
                [&](const auto& value) { return value.original_type == "Korriban"; });
            expect(korriban_row != planned.value().locations().end() && korriban_row->planet, "Korriban is a stock planet");
            if (korriban_row != planned.value().locations().end() && korriban_row->planet) {
                const auto korriban = std::find_if(observer.planets.begin(), observer.planets.end(),
                    [&](const auto& value) { return value.planet == korriban_row->planet->id; });
                expect(korriban != observer.planets.end(), "Korriban has an observer row");
                if (korriban != observer.planets.end()) {
                    gc::IntelligenceContext context;
                    context.observer = local; context.local_player = observer.solo_reference_human;
                    context.allegiance = korriban->allegiance; context.target_owner = korriban->target_owner;
                    context.space_owner = korriban->space_owner; context.ground_owner = korriban->ground_owner;
                    context.space_stealth = korriban->space_stealth; context.ground_stealth = korriban->ground_stealth;
                    context.space_level = korriban->space_level; context.ground_level = korriban->ground_level;
                    context.minimum_visible_level = threshold; context.mask = player->default_intelligence;
                    context.own_orbit = true;
                    const auto passive = gc::planet_knowledge(context);
                    expect(!passive.fleet_presence && !passive.fleet_count && !passive.fleet_contents,
                        "an own fleet in orbit alone does not reveal the foreign fleet");
                    expect(!passive.space_level || korriban->space_level >= threshold,
                        "an own fleet in orbit alone does not reveal the starbase level below the Empire threshold");
                    using gc::Intelligence;
                    context.mask |= gc::bit(Intelligence::space_level) | gc::bit(Intelligence::ground_level)
                        | gc::bit(Intelligence::fleet_presence) | gc::bit(Intelligence::fleet_count)
                        | gc::bit(Intelligence::fleet_contents) | gc::bit(Intelligence::ground_count)
                        | gc::bit(Intelligence::ground_contents) | gc::bit(Intelligence::structures)
                        | gc::bit(Intelligence::political_control);
                    const auto probed = gc::planet_knowledge(context);
                    expect(probed.space_level && probed.ground_level && probed.fleet_contents && probed.fleet_count
                        && probed.structures && !probed.income && !probed.income_breakdown,
                        "an active probe reveals bases, fleet contents and structures but no income");
                    std::cout << "korriban passive fleet_contents=" << passive.fleet_contents << " space_level=" << passive.space_level
                              << " probed fleet_contents=" << probed.fleet_contents << " space_level=" << probed.space_level << '\n';
                }
            }
        }
    }
}
// G3: malformed hero data and invalid ruined income degrade through the actual startup callbacks.
void installed_guard_load_notes(bool production_guard = false) {
    using Fixed = eawr::sim::math::Fixed;
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: GC load-note startup requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto base = eawr::vfs::Vfs::mount(mounts).value();
    const auto directory = std::filesystem::temp_directory_path() / ("gc-hero-load-notes-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{directory};
    const auto original = base.open("data/xml/namedherounits.xml").value();
    std::string text(reinterpret_cast<const char*>(original.data()), original.size());
    const std::regex neutral_cost("<Neutralization_Cost>[^<]*</Neutralization_Cost>", std::regex::icase);
    std::vector<std::pair<std::size_t, std::size_t>> costs;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), neutral_cost); it != std::sregex_iterator(); ++it)
        costs.emplace_back(static_cast<std::size_t>(it->position()), static_cast<std::size_t>(it->length()));
    if (costs.size() < 2) throw std::runtime_error("neutralization fixture needs two authored costs");
    text.replace(costs[1].first, costs[1].second, "<Neutralization_Cost>broken</Neutralization_Cost>");
    text.replace(costs[0].first, costs[0].second, "<Neutralization_Cost>-1.0</Neutralization_Cost>");
    const std::regex neutral_curve("<Cost_Mod_By_Base_Level>[^<]*</Cost_Mod_By_Base_Level>", std::regex::icase);
    const std::regex history_curve("<Cost_Mod_By_Previous_Neutralizations>[^<]*</Cost_Mod_By_Previous_Neutralizations>", std::regex::icase);
    if (!std::regex_search(text, neutral_curve) || !std::regex_search(text, history_curve))
        throw std::runtime_error("neutralization fixture needs base and history curves");
    text = std::regex_replace(text, neutral_curve, "<Cost_Mod_By_Base_Level>1.0,1.0, 1.0, 1.0</Cost_Mod_By_Base_Level>");
    text = std::regex_replace(text, history_curve, "<Cost_Mod_By_Previous_Neutralizations>0,0, 1,2, 1,3</Cost_Mod_By_Previous_Neutralizations>");
    text = std::regex_replace(text, std::regex("<Min_Respawn_Time_Per_Tech_Level>[^<]*</Min_Respawn_Time_Per_Tech_Level>", std::regex::icase),
        "<Min_Respawn_Time_Per_Tech_Level>broken</Min_Respawn_Time_Per_Tech_Level>");
    text = std::regex_replace(text, std::regex("</HeroUnit>", std::regex::icase),
        "<Respawn_Tied_To_Structure>Missing_Guard_Structure</Respawn_Tied_To_Structure></HeroUnit>");
    std::filesystem::create_directories(directory / "xml");
    { std::ofstream out(directory / "xml/namedherounits.xml"); out << text; }
    // legacy #8529: authored sabotage costs of -1 and 0 load (no refusal) and leave no target; a positive cost is kept (WGCH-97).
    std::vector<std::string> sabotage_probe_types;
    {
        const auto structures = base.open("data/xml/specialstructures.xml").value();
        std::string sabotage_text(reinterpret_cast<const char*>(structures.data()), structures.size());
        const std::regex sabotage_cost("<Sabotage_Cost_Credits>[^<]*</Sabotage_Cost_Credits>", std::regex::icase);
        std::vector<std::pair<std::size_t, std::size_t>> sabotage_costs;
        for (auto it = std::sregex_iterator(sabotage_text.begin(), sabotage_text.end(), sabotage_cost); it != std::sregex_iterator(); ++it)
            sabotage_costs.emplace_back(static_cast<std::size_t>(it->position()), static_cast<std::size_t>(it->length()));
        if (sabotage_costs.size() < 3) throw std::runtime_error("sabotage fixture needs three authored costs");
        const char* replacements[] = {"-1", "0", "7"};
        for (int i = 2; i >= 0; --i) {
            const auto at = sabotage_costs[static_cast<std::size_t>(i)];
            const auto name_at = sabotage_text.rfind("Name=\"", at.first);
            const auto name_end = sabotage_text.find('"', name_at + 6);
            if (name_at == std::string::npos || name_end == std::string::npos) throw std::runtime_error("sabotage fixture owner name missing");
            sabotage_probe_types.insert(sabotage_probe_types.begin(), sabotage_text.substr(name_at + 6, name_end - name_at - 6));
            sabotage_text.replace(at.first, at.second, std::string("<Sabotage_Cost_Credits>") + replacements[i] + "</Sabotage_Cost_Credits>");
        }
        std::filesystem::create_directories(directory / "xml");
        std::ofstream out(directory / "xml/specialstructures.xml"); out << sabotage_text;
    }
    std::string guarded_initial_base;
    if (production_guard) {
        const auto originals = eawr::data::load_catalog(base, eawr::data::Profile::foc).value();
        const auto stock_types = eawr::units::galactic_type_table(originals.catalog);
        const auto selected = std::find_if(stock_types.types.begin(), stock_types.types.end(), [](const auto& type) {
            return type.object_class == "SpaceUnit" && type.file != "data/xml/namedherounits.xml"
                && type.required_star_base_level.value_or(0) > 0
                && type.build_cost_credits.value_or(Fixed{}).raw() > 0
                && std::find(type.behavior.begin(), type.behavior.end(), "DUMMY_STARSHIP") != type.behavior.end();
        });
        if (selected == stock_types.types.end()) throw std::runtime_error("production guard fixture has no authored starship");
        const auto stock_data = eawr::data::galactic::load_galactic_data(base, originals.catalog).value();
        const auto* definition = stock_data.campaign("Sandbox_Equal_Footing_Rebel");
        if (!definition) throw std::runtime_error("production guard campaign is missing");
        const eawr::units::GalacticType* starting_base{};
        for (const auto& force : definition->starting_forces) {
            const auto* type = stock_types.find(force.type);
            if (type && type->object_class == "StarBase" && type->file != "data/xml/namedherounits.xml"
                && type->required_planets.empty()
                && type->build_advances_tech_level.value_or(0) == 0
                && std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_STAR_BASE") != type->behavior.end()) {
                starting_base = type; break;
            }
        }
        if (!starting_base) throw std::runtime_error("production guard fixture has no authored starting base");
        guarded_initial_base = starting_base->name;
        // A logical file can contribute definitions from several mounted layers. Copy the
        // catalog winners, rather than VFS::open's single file, to retain every identity.
        const auto escape = [](std::string_view value) {
            std::string result;
            for (const char ch : value) switch (ch) {
            case '&': result += "&amp;"; break;
            case '<': result += "&lt;"; break;
            case '>': result += "&gt;"; break;
            case '"': result += "&quot;"; break;
            default: result += ch; break;
            }
            return result;
        };
        const auto emit = [&](auto&& self, std::ostream& out, const eawr::data::XmlNode& node,
                              std::string_view extra = {}) -> void {
            out << '<' << node.name;
            for (const auto& attribute : node.attributes)
                out << ' ' << attribute.name << "=\"" << escape(attribute.value) << '\"';
            out << '>' << escape(node.raw_text);
            for (const auto& child : node.children) self(self, out, child, {});
            out << extra << "</" << node.name << ">\n";
        };
        for (const auto& file : std::set<std::string>{selected->file, starting_base->file}) {
            if (!file.starts_with("data/")) throw std::runtime_error("production fixture source is outside data");
            const auto path = directory / std::filesystem::path(file.substr(5));
            std::filesystem::create_directories(path.parent_path());
            std::ofstream out(path);
            out << "<Types>\n";
            for (const auto& entry : originals.catalog.definitions()) {
                if (!entry.active || !entry.namespace_winner || entry.category != eawr::data::Category::game_object
                    || entry.root.source.logical_path != file) continue;
                std::string_view extra;
                if (entry.id == selected->name) extra =
                    "<Tech_Level>-2</Tech_Level><Required_Star_Base_Level>99</Required_Star_Base_Level>"
                    "<Base_Level>99</Base_Level><Build_Advances_Tech_Level>-1</Build_Advances_Tech_Level>";
                if (entry.id == starting_base->name) extra =
                    "<Base_Level>99</Base_Level><Required_Star_Base_Level>1</Required_Star_Base_Level>"
                    "<Build_Cost_Credits>100</Build_Cost_Credits>";
                emit(emit, out, entry.root, extra);
            }
            out << "</Types>\n";
            if (!out) throw std::runtime_error("production guard overlay write failed");
        }
    }
    mounts.insert(mounts.begin(), {"hero-guard-fixture", directory, "data", {}});
    const auto files = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
    auto data = eawr::data::galactic::load_galactic_data(files, catalog.catalog).value();
    for (auto& planet : data.planets) planet.planet_destroyed_credit_value = Fixed::from_integer(-1).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    if (production_guard) {
        const auto* guarded = types.find(guarded_initial_base);
        if (!guarded || guarded->base_level != 99 || guarded->required_star_base_level != 1
            || guarded->build_cost_credits != Fixed::from_integer(100).value())
            throw std::runtime_error("starting base overlay did not retain its identity and authored values");
    }
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == "Rebel";
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
    }
    for (const auto& type : types.types) options.types.push_back({options.types.size() + 1, type.name});
    const auto plan = cp::plan_live_campaign_setup(files, data, types, "Sandbox_Equal_Footing_Rebel", options, "Normal_Default").value();
    const auto services = cp::prepare_live_campaign_services(files, catalog.catalog, data, types, plan, "Normal_Default").value();
    auto created = cp::CampaignRoot::create(plan, services);
    if (!created) throw std::runtime_error(eawr::core::format_diagnostic(created.error()));
    auto campaign = std::move(created).value();
    const auto notes = campaign.load_notes();
    for (const auto& [authored, classification] : {
            std::pair{"1.0,1.0, 1.0, 1.0", eawr::core::LoadCategory::retail_accepts},
            std::pair{"0,0, 1,2, 1,3", eawr::core::LoadCategory::unknown_degrade}}) {
        const auto note = std::find_if(notes.begin(), notes.end(), [&](const auto& n) {
            return n.code == "EAWR-LOAD-1238" && n.authored_value == authored;
        });
        expect(note != notes.end(), "duplicate neutralization curve reports its authored value");
        if (note != notes.end()) expect(note->classification == classification && !note->object.empty()
            && note->file == "data/xml/namedherounits.xml" && note->line.has_value()
            && note->layer.mod_id == "hero-guard-fixture"
            && (classification != eawr::core::LoadCategory::unknown_degrade || note->retail == "tie order unverified, capture needed"),
            "curve note records its source and evidence level");
    }
    if (production_guard) {
        for (const auto tag : {"Tech_Level", "Required_Star_Base_Level", "Base_Level"})
            expect(std::any_of(notes.begin(), notes.end(), [&](const auto& note) {
                return note.code == "EAWR-LOAD-1001" && note.tag == tag
                    && note.classification == eawr::core::LoadCategory::retail_accepts
                    && note.layer.mod_id == "hero-guard-fixture" && note.line.has_value()
                    && !note.file.empty() && !note.authored_value.empty();
            }), "G1 unusual XML levels load with B notes carrying the winning mod source");
        expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-1001" && note.tag == "Required_Star_Base_Level"
                && note.authored_value == "99" && note.effective_value == "99";
        }), "G1 requirement level 99 is retained through live preparation");
        expect(std::any_of(notes.begin(), notes.end(), [](const auto& note) {
            return note.code == "EAWR-LOAD-1035" && note.action == eawr::core::LoadAction::skipped_placement;
        }), "unsupported starting base emits C only when its placement is actually skipped");
        for (const auto& note : notes) if (note.code == "EAWR-LOAD-1035")
            expect(std::any_of(plan.forces().begin(), plan.forces().end(), [&](const auto& force) {
                const auto* original_type = plan.original_type(force.type);
                return original_type && original_type->name == note.object;
            }), "unused registered base prototypes do not emit a skipped-placement note");
        std::size_t intact_bases{};
        const auto base_binding = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(),
            [&](const auto& binding) { return binding.original_type == guarded_initial_base; });
        if (base_binding == plan.type_bindings().end()) throw std::runtime_error("guarded initial base identity is missing");
        for (const auto& producer : campaign.game()->galaxy().setup().production->planets)
            for (const auto& offer : producer.offers) if (offer.type == base_binding->id) {
                ++intact_bases;
                expect(offer.kind == gc::ProductionKind::starbase && offer.base_level == 99
                    && offer.required_space_level == 1 && offer.price == Fixed::from_integer(100).value()
                    && offer.direct_build_allowed, "skipping an initial base leaves its authored production offer intact");
            }
        expect(intact_bases > 0, "starting-base fixture exercises actual retained production offers");
    }
    for (const auto code : {"EAWR-LOAD-1230", "EAWR-LOAD-1231", "EAWR-LOAD-1232"})
        expect(std::any_of(notes.begin(), notes.end(), [&](const auto& note) {
            return note.code == code && note.classification == eawr::core::LoadCategory::unknown_degrade;
        }), "GC root snapshot includes every hero guard family");
    const auto& abilities = *campaign.game()->galaxy().setup().ability_host;
    for (const auto authored : {"-1.0", "broken"}) {
        const auto note = std::find_if(notes.begin(), notes.end(), [&](const auto& n) {
            return n.code == "EAWR-LOAD-1233" && n.authored_value == authored;
        });
        expect(note != notes.end(), std::string("unusual neutralization cost produces a note: ") + authored);
        if (note == notes.end()) continue;
        expect(!note->object.empty() && note->file == "data/xml/namedherounits.xml" && note->line.has_value()
            && note->layer.mod_id == "hero-guard-fixture", "neutralization note identifies the binding and winning source");
        const auto binding = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(),
            [&](const auto& b) { return b.original_type == note->object; });
        expect(binding != plan.type_bindings().end(), "neutralization note names a bound type");
        if (binding == plan.type_bindings().end()) continue;
        const auto target = std::find_if(abilities.neutralization_targets.begin(), abilities.neutralization_targets.end(),
            [&](const auto& t) { return t.type == binding->id; });
        if (std::string_view(authored) == "-1.0") {
            expect(note->classification == eawr::core::LoadCategory::retail_accepts
                && note->action == eawr::core::LoadAction::accepted && note->effective_value == "-1.0"
                && target != abilities.neutralization_targets.end() && target->cost == Fixed::from_integer(-1).value(),
                "negative cost is retained through startup");
        } else {
            expect(note->classification == eawr::core::LoadCategory::retail_accepts
                && note->action == eawr::core::LoadAction::accepted
                && note->effective_value == "0/" + std::to_string(Fixed::scale)
                && (target == abilities.neutralization_targets.end() || target->cost == Fixed{}), "nonnumeric cost is reported as retail zero; at most a siphon bearer keeps a row");
        }
    }
    for (std::size_t i = 0; i < sabotage_probe_types.size(); ++i) {
        const auto binding = std::find_if(plan.type_bindings().begin(), plan.type_bindings().end(),
            [&](const auto& b) { return b.original_type == sabotage_probe_types[i]; });
        if (binding == plan.type_bindings().end()) continue; // not bound into this campaign: nothing to check
        const auto entry = std::find_if(abilities.sabotage_costs.begin(), abilities.sabotage_costs.end(),
            [&](const auto& c) { return c.type == binding->id; });
        if (i < 2) expect(entry == abilities.sabotage_costs.end(), "a sabotage cost below one loads and leaves no sabotage target");
        else expect(entry != abilities.sabotage_costs.end() && entry->cost == Fixed::from_integer(7).value(), "a positive sabotage cost is kept");
    }
    expect(std::none_of(abilities.sabotage_costs.begin(), abilities.sabotage_costs.end(), [](const auto& c) { return c.cost.raw() <= 0; }),
        "no stored sabotage cost is below one");
    expect(abilities.ruined_income.empty(), "invalid ruined income retains ordinary income");
    bool theft_seen{};
    for (const auto& profile : abilities.profiles) {
        expect(profile.respawn_structure == 0, "unresolved hero structure dependency cleared");
        if (profile.theft) { theft_seen = true; expect(profile.theft->absence_min.empty() && profile.theft->absence_max.empty(), "malformed theft arrays clear both"); }
    }
    expect(theft_seen, "installed hero fixture exercised theft parsing");
    const auto identities = eawr::checkpoint::game_identities(campaign.game()->galaxy().setup());
    const auto saved_result = eawr::checkpoint::save_game_checkpoint(*campaign.game(), identities);
    if (!saved_result) throw std::runtime_error(eawr::core::format_diagnostic(saved_result.error()));
    const auto& saved = saved_result.value();
    const eawr::platform::ThreadWorkerAdapter checkpoint_executor(1);
    auto loaded = eawr::checkpoint::load_game_checkpoint(saved, identities, {}, checkpoint_executor);
    if (!loaded) throw std::runtime_error(eawr::core::format_diagnostic(loaded.error()));
    const auto restored = std::move(loaded).value();
    expect(restored.session.galaxy().setup().ability_host == campaign.game()->galaxy().setup().ability_host,
        "negative neutralization cost survives checkpoint round trip");
    const auto& original_control = *campaign.game()->galaxy().setup().control;
    const auto& restored_control = *restored.session.galaxy().setup().control;
    expect(!original_control.planets.empty() && restored_control.planets.size() == original_control.planets.size(),
        "stock checkpoint retains the planet control table");
    for (std::size_t i = 0; i < original_control.planets.size() && i < restored_control.planets.size(); ++i)
        expect(restored_control.planets[i].planet == original_control.planets[i].planet
            && restored_control.planets[i].ground_layout == original_control.planets[i].ground_layout,
            "stock checkpoint retains each planet ground layout");
    const auto snapshot_again = services.load_notes();
    const auto expected_snapshot = eawr::core::load_notes_json(notes);
    const auto expected_provider = production_guard ? eawr::core::load_notes_json(services.load_notes()) : expected_snapshot;
    if (eawr::core::load_notes_json(snapshot_again) != expected_provider) {
        // Name what differs, so a failure is diagnosable from the log alone.
        const auto describe = [](const auto& note) { return note.code + " " + note.object + " " + note.tag + " " + note.authored_value; };
        std::set<std::string> left, right;
        for (const auto& note : snapshot_again) left.insert(describe(note));
        for (const auto& note : notes) right.insert(describe(note));
        std::cout << "load notes: provider " << snapshot_again.size() << ", root " << notes.size() << std::endl;
        std::size_t shown{};
        for (const auto& row : right) if (!left.contains(row) && shown++ < 12) std::cout << "  only in root: " << row << std::endl;
        shown = 0;
        for (const auto& row : left) if (!right.contains(row) && shown++ < 12) std::cout << "  only in provider: " << row << std::endl;
    }
    expect(eawr::core::load_notes_json(snapshot_again) == expected_provider,
        "GC provider snapshot merge is deterministic and idempotent");
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto session = gc::GalacticSession::create(campaign.game()->galaxy().setup()).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers); std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(session.step(executor).value().state_hash.get());
        if (workers == 1) baseline = hashes; else expect(hashes == baseline, "degraded hero campaign continues deterministically");
    }
    class HeldDriver final : public eawr::platform::LiveGameStepDriver {
        eawr::core::Result<std::optional<cp::GameTick>> step(eawr::platform::LiveGameStepContext&,
            std::span<const eawr::platform::LiveGameOrder>, std::uint64_t) override {
            return eawr::core::Result<std::optional<cp::GameTick>>::success(std::nullopt);
        }
    };
    std::vector<eawr::core::LoadNote> local_notes(notes.begin(), notes.end());
    auto owner = std::make_shared<cp::CampaignRoot>(std::move(campaign));
    auto agreement = std::make_shared<eawr::platform::PreparedLiveAgreement>();
    agreement->session = std::shared_ptr<cp::GameSession>(owner, owner->game());
    agreement->load_notes = std::move(local_notes);
    std::vector<eawr::core::LoadNote> published;
    eawr::platform::LiveGameSession::Options live;
    live.step_driver = std::make_shared<HeldDriver>();
    live.load_note_sink = [&](std::span<const eawr::core::LoadNote> rows) { published.assign(rows.begin(), rows.end()); };
    const auto started = eawr::platform::LiveGameSession::start(std::move(agreement), std::move(live));
    expect(static_cast<bool>(started) && eawr::core::load_notes_json(published) == expected_snapshot,
        "MP agreement start hands GC snapshot to the shared load-note sink");
    auto solo = cp::CampaignRoot::create(plan, services);
    expect(static_cast<bool>(solo), "second campaign root starts");
    published.clear();
    eawr::platform::LiveGameSession::Options solo_live;
    solo_live.load_note_sink = [&](std::span<const eawr::core::LoadNote> rows) { published.assign(rows.begin(), rows.end()); };
    const auto solo_started = eawr::platform::LiveGameSession::start(std::move(solo).value(), std::move(solo_live));
    expect(static_cast<bool>(solo_started) && eawr::core::load_notes_json(published) == expected_snapshot,
        "root start hands GC snapshot to the shared load-note sink");
    if (!production_guard) {
        const auto malformed = std::regex_replace(text, neutral_curve,
            "<Cost_Mod_By_Base_Level>broken</Cost_Mod_By_Base_Level>");
        { std::ofstream out(directory / "xml/namedherounits.xml"); out << malformed; }
        const auto bad_files = eawr::vfs::Vfs::mount(mounts).value();
        const auto bad_catalog = eawr::data::load_catalog(bad_files, eawr::data::Profile::foc).value();
        const auto bad_data = eawr::data::galactic::load_galactic_data(bad_files, bad_catalog.catalog).value();
        const auto bad_types = eawr::units::galactic_type_table(bad_catalog.catalog);
        const auto bad_plan = cp::plan_live_campaign_setup(bad_files, bad_data, bad_types,
            "Sandbox_Equal_Footing_Rebel", options, "Normal_Default").value();
        const auto bad_services = cp::prepare_live_campaign_services(bad_files, bad_catalog.catalog, bad_data,
            bad_types, bad_plan, "Normal_Default").value();
        const auto bad_root = cp::CampaignRoot::create(bad_plan, bad_services);
        expect(!bad_root, "malformed curve remains an error");
        if (!bad_root) {
            const auto& error = bad_root.error();
            expect(error.code == "EAWR-SIM-0501" && error.logical_path == "data/xml/namedherounits.xml"
                && error.line.has_value() && error.message.find("Cost_Mod_By_Base_Level for ") != std::string::npos,
                "malformed neutralization diagnostic identifies type and source");
        }
    }
}
// WGEP-27 / PU-14: the Max_Build_Queue reader. Stock omits the tag (code default 5, WPR-30); an authored value is the cap.
void galactic_queue_cap_constant() {
    const auto cap = [](std::optional<std::string_view> text) { return cp::galactic_human_queue_cap(text); };
    expect(cap(std::nullopt) && cap(std::nullopt).value() == 5, "an omitted Max_Build_Queue keeps the code default 5");
    expect(cap(std::string_view("")) && cap(std::string_view("")).value() == 5 && cap(std::string_view("TBD")) && cap(std::string_view("TBD")).value() == 5,
        "an empty or TBD placeholder is an omitted tag");
    expect(cap(std::string_view("3")) && cap(std::string_view("3")).value() == 3, "an authored 3 caps at 3");
    expect(cap(std::string_view(" 12 ")) && cap(std::string_view(" 12 ")).value() == 12 && cap(std::string_view("+7")) && cap(std::string_view("+7")).value() == 7,
        "whitespace and a plus sign are read as the retail integer parser reads them");
    expect(cap(std::string_view("62")) && cap(std::string_view("62")).value() == 62, "the largest supported cap");
    expect(cap(std::string_view("2.5")) && cap(std::string_view("2.5")).value() == 2, "a fraction reads as its integer part, as the tactical reader does");
    // WGEP-174: retail honours any cap; zero and negative caps refuse every human buy and are accepted (as 0), also the garbage
    // text its signed reader reads as 0.
    for (const char* zero : {"0", "-1", "-62", "-2147483648", "abc"})
        expect(cap(std::string_view(zero)) && cap(std::string_view(zero)).value() == 0,
            std::string("Max_Build_Queue ") + zero + " is accepted as a cap of 0 (every human buy refused)");
    expect(cap(std::string_view("1")) && cap(std::string_view("1")).value() == 1, "an authored 1 caps at 1");
    expect(cap(std::string_view("5")) && cap(std::string_view("5")).value() == 5, "an authored 5 equals the stock cap");
    // WGEP-174: a cap of 63 or more is used as authored; text past the 32-bit range saturates as in the shared integer reader.
    for (const auto& [text, value] : {std::pair{"63", 63U}, std::pair{"1000000", 1000000U}, std::pair{"2147483647", 2147483647U},
             std::pair{"99999999999", 2147483647U}})
        expect(cap(std::string_view(text)) && cap(std::string_view(text)).value() == value,
            std::string("Max_Build_Queue ") + text + " is the cap as authored");
}
// LSA-17/18: temporary XML overlays exercise the live readers and full campaign root.
void installed_retail_production_numbers() {
    using Fixed = eawr::sim::math::Fixed;
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: retail production numbers require EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto base = eawr::vfs::Vfs::mount(mounts).value();
    const auto catalog = eawr::data::load_catalog(base, eawr::data::Profile::foc).value();
    const auto text = [&](std::string_view path) {
        const auto bytes = base.open(path).value();
        return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    const auto constants = text("data/xml/gameconstants.xml");
    const auto difficulty = text("data/xml/difficultyadjustments.xml");
    std::map<std::string, std::string> faction_files;
    for (const auto& definition : catalog.catalog.definitions()) if (definition.category == eawr::data::Category::faction
        && definition.active && !faction_files.contains(definition.root.source.logical_path))
        faction_files.emplace(definition.root.source.logical_path, text(definition.root.source.logical_path));
    // CTest's working directory is the build tree; retail and mod folders are read-only inputs.
    const auto directory = std::filesystem::current_path() / ("retail-production-numbers-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{directory};
    const auto write = [&](std::string_view logical, const std::string& xml) {
        if (!logical.starts_with("data/")) throw std::runtime_error("numeric overlay requires a canonical data path");
        const auto path = directory / std::filesystem::path(logical.substr(5));
        std::filesystem::create_directories(path.parent_path());
        std::ofstream out(path); out << xml;
        if (!out) throw std::runtime_error("numeric fixture overlay write failed");
    };
    const auto replace = [](std::string xml, const std::string& tag, const std::string& value) {
        const std::regex pattern("<" + tag + "\\b[^>]*>[^<]*</" + tag + "\\s*>", std::regex::icase);
        return std::regex_replace(xml, pattern, "<" + tag + ">" + value + "</" + tag + ">");
    };
    const auto load = [&](unsigned family, const std::string& value, bool omit_benefits = false, std::string_view queue = {}) {
        auto changed = replace(constants, "Production_Speed_Factor", family == 0 ? value : "1");
        for (unsigned i = 0; i < 5; ++i)
            changed = replace(std::move(changed), "Production_Speed_Mod_Base_Vs_Tech_" + std::to_string(i), family == 1 ? value : "1");
        // WGEP-27: an authored Max_Build_Queue (stock omits the tag) is the galactic human queue cap.
        if (!queue.empty()) changed.insert(changed.rfind("</GameConstants"), "<Max_Build_Queue>" + std::string(queue) + "</Max_Build_Queue>");
        write("data/xml/gameconstants.xml", changed);
        write("data/xml/difficultyadjustments.xml", replace(difficulty, "Galactic_Build_Time_Multiplier", family == 2 ? value : "1"));
        for (const auto& [path, original] : faction_files) {
            auto faction = replace(original, "Corruption_Galactic_Production_Price_Multipliers", (family == 3 ? value : "1") + " 0.5");
            faction = replace(std::move(faction), "Corruption_Galactic_Production_Time_Multipliers", (family == 3 ? value : "1") + " 0.5");
            if (omit_benefits) faction = std::regex_replace(faction,
                std::regex("<Benefits_From_Corruption\\b[^>]*>[^<]*</Benefits_From_Corruption\\s*>", std::regex::icase), "");
            write(path, faction);
        }
        auto layered = mounts;
        layered.insert(layered.begin(), {"numeric-fixture", directory, "data", {}});
        const auto fs = eawr::vfs::Vfs::mount(layered).value();
        const auto loaded = eawr::data::load_catalog(fs, eawr::data::Profile::foc).value();
        const auto data = eawr::data::galactic::load_galactic_data(fs, loaded.catalog).value();
        const auto types = eawr::units::galactic_type_table(loaded.catalog);
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool human = faction.name == "Rebel";
            if (human) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
        }
        std::vector<std::string> names;
        for (const auto& type : types.types) names.push_back(type.name);
        std::sort(names.begin(), names.end());
        for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
        const auto plan = cp::plan_live_campaign_setup(fs, data, types, "Sandbox_Equal_Footing_Rebel", options, "Normal_Default").value();
        auto services = cp::prepare_live_campaign_services(fs, loaded.catalog, data, types, plan, "Normal_Default");
        if (!services) throw std::runtime_error("retail numbers family=" + std::to_string(family) + " value=" + value + ": " + services.error().message);
        auto campaign = cp::CampaignRoot::create(plan, services.value());
        if (!campaign) throw std::runtime_error("retail numbers family=" + std::to_string(family) + " value=" + value + ": " + campaign.error().message);
        if (family == 4 && value == "1" && !omit_benefits) {
            // Compare the complete setup and trace with the pre-memo offer implementation.
            const auto reference_load = [&](bool legacy) {
                eawr::data::tag_trace::Recording recording;
                auto providers = legacy
                    ? cp::test_reference_prepare_live_campaign_services(fs, loaded.catalog, data, types, plan, "Normal_Default")
                    : cp::prepare_live_campaign_services(fs, loaded.catalog, data, types, plan, "Normal_Default");
                if (!providers) throw std::runtime_error("reference providers: " + providers.error().message);
                auto root_result = cp::CampaignRoot::create(plan, providers.value());
                if (!root_result) throw std::runtime_error("reference root: " + root_result.error().message);
                const auto notes_json = eawr::core::load_notes_json(providers.value().load_notes());
                const auto diagnostics = providers.value().load_diagnostics;
                auto trace = recording.finish();
                auto setup = root_result.value().game()->galaxy().setup();
                std::vector<std::string> refusals;
                if (setup.production->planets.size() < 2) throw std::runtime_error("reference refusal fixture needs multiple planets");
                for (unsigned broken = 0; broken != 3; ++broken) {
                    auto altered = setup;
                    if (broken == 0) altered.control->state.front().target_player = std::numeric_limits<gc::PlayerId>::max();
                    else if (broken == 1) altered.production->planets.front().planet = std::numeric_limits<gc::PlanetId>::max();
                    else altered.production->planets.back().planet = std::numeric_limits<gc::PlanetId>::max();
                    auto result = providers.value().stock_production(plan, altered);
                    refusals.push_back(result ? "unexpected success" : result.error().code + ":" + result.error().message);
                }
                return std::tuple{std::move(setup), notes_json, diagnostics, std::move(trace), std::move(refusals)};
            };
            const auto [reference_setup, reference_notes, reference_diagnostics, reference_trace, reference_refusals] = reference_load(true);
            const auto [memo_setup, memo_notes, memo_diagnostics, memo_trace, memo_refusals] = reference_load(false);
            expect(reference_setup.production == memo_setup.production, "legacy and memo production setups are identical");
            expect(reference_setup.income == memo_setup.income, "legacy and memo income setups are identical");
            // #12847: the reference works every planet out by itself. The recorded start and every hash are the same.
            const auto distinct_tables = [](const gc::GalacticSetup& value) {
                std::set<const gc::ProductionOffer*> tables;
                for (const auto& planet : value.production->planets) tables.insert(planet.offers.data());
                return tables.size();
            };
            expect(distinct_tables(reference_setup) == reference_setup.production->planets.size()
                && distinct_tables(memo_setup) < memo_setup.production->planets.size(), "only the memo setup shares offer tables, up to the running game");
            std::vector<std::string> reference_hashes;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                const auto run = [&](const gc::GalacticSetup& value) {
                    auto session = gc::GalacticSession::create(value).value();
                    std::vector<std::string> hashes;
                    for (int tick = 0; tick < 3; ++tick) hashes.push_back(session.step(executor).value().state_hash.get());
                    return std::pair{std::move(hashes), gc::write_replay(session.record()).value()};
                };
                const auto each = run(reference_setup), joined = run(memo_setup);
                expect(each == joined, "shared offer tables give the same hashes and recording");
                if (workers == 1U) reference_hashes = joined.first;
                expect(joined.first == reference_hashes, "shared offer tables are equal on 1/2/4/8 workers");
            }
            expect(reference_setup.ability_host == memo_setup.ability_host, "legacy and memo ability setups are identical");
            expect(reference_notes == memo_notes, "legacy and memo load notes are identical");
            expect(reference_diagnostics.size() == memo_diagnostics.size()
                && std::equal(reference_diagnostics.begin(), reference_diagnostics.end(), memo_diagnostics.begin(),
                    [](const auto& a, const auto& b) {
                        return std::tie(a.code, a.severity, a.message, a.logical_path, a.line, a.column, a.source_id)
                            == std::tie(b.code, b.severity, b.message, b.logical_path, b.line, b.column, b.source_id);
                    }), "legacy and memo load diagnostics are identical");
            expect(reference_trace == memo_trace, "legacy and memo XML tag traces are identical");
            expect(reference_refusals == memo_refusals && reference_refusals.size() == 3
                && reference_refusals[0].find("production owner is unbound") != std::string::npos
                && reference_refusals[1].find("unbound production planet") != std::string::npos
                && reference_refusals[2].find("unbound production planet") != std::string::npos,
                "legacy and memo refuse unbound owner and planet at the same offer");
            auto unbound_corruption = data;
            for (auto& faction : unbound_corruption.factions) faction.benefits_from_corruption.reset();
            const auto corruption_refusal = [&](bool legacy) {
                auto providers = legacy
                    ? cp::test_reference_prepare_live_campaign_services(fs, loaded.catalog, unbound_corruption, types, plan, "Normal_Default")
                    : cp::prepare_live_campaign_services(fs, loaded.catalog, unbound_corruption, types, plan, "Normal_Default");
                if (!providers) return providers.error().code + ":" + providers.error().message;
                auto result = providers.value().stock_production(plan, reference_setup);
                return result ? std::string("success") : result.error().code + ":" + result.error().message;
            };
            const auto legacy_corruption_refusal = corruption_refusal(true);
            // Service preparation assigns the retail false default before either offer
            // callback runs, so omitted eligibility cannot reach its unbound refusal.
            expect(legacy_corruption_refusal == "success"
                && legacy_corruption_refusal == corruption_refusal(false),
                "legacy and memo accept omitted corruption eligibility via the same default");
            if (!reference_setup.production || reference_setup.production->planets.empty()
                    || reference_setup.production->planets.front().offers.empty())
                throw std::runtime_error("reference refusal fixture requires a production offer");
            const auto target_id = reference_setup.production->planets.front().offers.front().type;
            const auto* target = plan.original_type(target_id);
            if (!target) throw std::runtime_error("reference refusal fixture requires an original type");
            for (const auto* tag : {"Cinematic_Object_Only", "Build_Can_Be_Unlocked_By_Slicer"}) {
                // A nonempty scalar is always accepted by the retail bool parser. An empty
                // node with a child reaches the reader but has no valid scalar value.
                const std::vector<eawr::data::ValueOverride> overrides{
                    {target->name, tag, {""}}, {target->name, std::string(tag) + "/FixtureChild", {"x"}}};
                auto altered_catalog = eawr::data::with_overrides(loaded.catalog, overrides);
                if (!altered_catalog) throw std::runtime_error("reference refusal catalog override failed");
                const auto refusal = [&](bool legacy) {
                    auto providers = legacy
                        ? cp::test_reference_prepare_live_campaign_services(fs, altered_catalog.value(), data, types, plan, "Normal_Default")
                        : cp::prepare_live_campaign_services(fs, altered_catalog.value(), data, types, plan, "Normal_Default");
                    if (!providers) return providers.error().code + ":" + providers.error().message;
                    auto result = cp::CampaignRoot::create(plan, providers.value());
                    return result ? std::string("unexpected success") : result.error().code + ":" + result.error().message;
                };
                const auto old_failure = refusal(true);
                const auto new_failure = refusal(false);
                expect(old_failure == new_failure && old_failure != "unexpected success",
                    "legacy and memo refuse the same malformed cinematic or slicer flag");
            }
            // Reusing the same prepared services must not retain a previous callback's memo.
            const auto& setup = campaign.value().game()->galaxy().setup();
            auto production_first = services.value().stock_production(plan, setup);
            auto income_first = services.value().income(plan, setup);
            auto ability_first = services.value().ability_host(plan, setup);
            const auto notes = eawr::core::load_notes_json(services.value().load_notes());
            auto production_again = services.value().stock_production(plan, setup);
            auto income_again = services.value().income(plan, setup);
            auto ability_again = services.value().ability_host(plan, setup);
            expect(production_first && production_again && production_first.value() == production_again.value(),
                "repeated stock production callbacks retain every offer and placement field");
            expect(income_first && income_again && income_first.value() == income_again.value(),
                "repeated income callbacks retain unrounded prices and times");
            expect(ability_first && ability_again && ability_first.value() == ability_again.value(),
                "repeated ability callbacks retain every authored profile");
            expect(notes == eawr::core::load_notes_json(services.value().load_notes()),
                "repeated setup callbacks preserve published load notes");
        }
        if (omit_benefits) {
            for (const auto& binding : plan.player_bindings()) {
                const auto* faction = data.faction(binding.faction);
                expect(faction && !faction->benefits_from_corruption.has_value(), "WGS-94 omission reaches the real XML loader");
                const auto prefix = binding.faction + ": Benefits_From_Corruption";
                expect(std::count_if(services.value().load_diagnostics.begin(), services.value().load_diagnostics.end(), [&](const auto& note) {
                    return note.code == "campaign_omitted_faction_tag" && note.severity == eawr::core::Severity::warning
                        && note.message.starts_with(prefix) && note.message.find("false constructor default (WGS-94)") != std::string::npos;
                }) == 1, "WGS-94 real XML omission emits exactly one existing load note per bound faction");
            }
        }
        return std::pair{campaign.value().game()->galaxy().setup(), plan};
    };
    const auto baseline = load(4, "1");
    expect(baseline.first.production.has_value() && baseline.first.economy_corruption.has_value(), "numeric fixture baseline reaches full production and corruption campaign setup");
    expect(baseline.first.production->maximum_human_queue == 5, "WGEP-27 stock omits Max_Build_Queue: the human queue cap is the code default 5");
    const auto queued = load(4, "1", false, "3");
    expect(queued.first.production && queued.first.production->maximum_human_queue == 3,
        "WGEP-27 an authored Max_Build_Queue of 3 caps the galactic human queue at 3");
    const auto long_queue = load(4, "1", false, "100");
    expect(long_queue.first.production && long_queue.first.production->maximum_human_queue == 100,
        "WGEP-174 an authored Max_Build_Queue of 100 starts the campaign with a cap of 100");
    const auto omitted = load(4, "1", true);
    expect(omitted.first.economy_corruption && std::all_of(omitted.first.economy_corruption->players.begin(), omitted.first.economy_corruption->players.end(),
        [](const auto& player) { return !player.benefits; }), "WGS-94 real XML omission defaults the raw economy catalog flag false for playable factions too");
    expect(omitted.first.movement && std::all_of(omitted.first.movement->players.begin(), omitted.first.movement->players.end(),
        [](const auto& player) { return !player.benefits_from_corruption; }), "WGS-94 real XML omission defaults movement eligibility false");
    const auto missing = cp::prepare_corruption_economy(base, eawr::data::Catalog{}, baseline.second, baseline.first);
    expect(missing && missing.value().players.size() == baseline.first.players.size(),
        "G3 a missing catalog faction retains an inert economy player");
    auto missing_data = eawr::data::galactic::load_galactic_data(base, catalog.catalog).value();
    std::erase_if(missing_data.factions, [](const auto& faction) { return faction.name == "Rebel"; });
    const auto missing_services = cp::prepare_live_campaign_services(base, catalog.catalog, missing_data,
        eawr::units::galactic_type_table(catalog.catalog), baseline.second, "Normal_Default");
    expect(!missing_services, "WGS-94 a missing faction record still refuses full live setup");
    for (unsigned family = 0; family < 4; ++family) for (const auto value : {"-1.5", "0", "text", "2.7"}) {
        const auto parsed = std::string_view(value) == "text" ? Fixed{} : Fixed::from_decimal(value).value();
        const auto [setup, plan] = load(family, value);
        expect(setup.production.has_value() && setup.economy_corruption.has_value(), "every signed/zero/text/fraction XML fixture reaches campaign load");
        std::size_t checked{};
        for (std::size_t i = 0; i < setup.production->planets.size(); ++i) {
            const auto& planet = setup.production->planets[i];
            const auto& before = baseline.first.production->planets[i];
            const bool human = std::any_of(setup.seats.begin(), setup.seats.end(), [&](const auto& seat) {
                return seat.player == planet.target_owner && seat.kind == gc::SeatKind::human;
            });
            const auto corruption = std::find_if(setup.economy_corruption->players.begin(), setup.economy_corruption->players.end(),
                [&](const auto& row) { return row.player == planet.target_owner; });
            for (std::size_t j = 0; j < planet.offers.size(); ++j) {
                const auto& offer = planet.offers[j]; const auto& old = before.offers[j];
                const auto* original = plan.original_type(offer.type);
                if (!original || old.seconds.raw() <= 0 || original->build_time_reduced_by_multiple_factories.value_or(false)) continue;
                bool applies = family == 0;
                if (family == 1) applies = offer.domain == gc::ProductionDomain::space && planet.space_level > 0
                    && planet.space_level - original->tech_level.value_or(0) - 1 >= 0;
                if (family == 2) applies = !human;
                if (family == 3) applies = corruption != setup.economy_corruption->players.end() && !corruption->benefits && offer.affiliated;
                if (!applies) continue;
                ++checked;
                expect(offer.seconds == gc::production_product(old.seconds, parsed), "XML production factor retains its retail signed/zero/text/fraction value in the loaded offer");
                if (family == 3) expect(offer.price == gc::production_price(gc::production_product(old.price, parsed)),
                    "XML corruption price list first token reaches signed offer pricing");
            }
        }
        expect(checked > 0, "every production factor family has an observable loaded offer");
        if (family == 3) {
            std::size_t vectors{};
            for (const auto& player : setup.economy_corruption->players) if (player.playable && !player.benefits) {
                ++vectors;
                expect(player.price[0] == parsed && player.time[0] == parsed
                    && player.price[1] == Fixed::from_ratio(1, 2).value() && player.time[1] == Fixed::from_ratio(1, 2).value(),
                    "planet economy loader retains both XML float-sequence tokens");
            }
            expect(vectors > 0, "corruption-vector XML case checks real playable faction rows");
        }
        std::cout << "retail production family=" << family << " value=" << value << " offers=" << checked << " loaded=yes\n";
    }
    // LSA-02's economy consumer must not reintroduce a whole-number gate after the data loader.
    // Use the baseline plan to isolate this reread from the separate faction-data parser contract.
    for (const auto& [path, original] : faction_files)
        write(path, replace(original, "Displayed_Tech_Level_Adjustment", "-2.7"));
    auto layered = mounts; layered.insert(layered.begin(), {"numeric-fixture", directory, "data", {}});
    const auto fs = eawr::vfs::Vfs::mount(layered).value();
    const auto modified = eawr::data::load_catalog(fs, eawr::data::Profile::foc).value();
    const auto economy = cp::prepare_corruption_economy(fs, modified.catalog, baseline.second, baseline.first).value();
    std::size_t adjustments{};
    for (const auto& binding : baseline.second.player_bindings()) {
        const auto* faction = modified.catalog.find(binding.faction, eawr::data::Category::faction);
        if (!faction || std::none_of(faction->root.children.begin(), faction->root.children.end(), [](const auto& node) {
            return node.name == "Displayed_Tech_Level_Adjustment";
        })) continue;
        const auto player = std::find_if(economy.players.begin(), economy.players.end(), [&](const auto& row) { return row.player == binding.player.player_id; });
        expect(player != economy.players.end() && player->displayed_tech_adjustment == -2,
            "fractional faction adjustment reread uses atoi truncation instead of rejecting real XML");
        ++adjustments;
    }
    expect(adjustments > 0, "fractional faction-adjustment fixture checks at least one authored real-loader row");
    // AU-80/81 ignore placeholders, retaining the same fresh false default as an omitted tag.
    for (const auto& [path, original] : faction_files)
        write(path, replace(original, "Benefits_From_Corruption", "TBD"));
    const auto placeholder_fs = eawr::vfs::Vfs::mount(layered).value();
    const auto placeholder_catalog = eawr::data::load_catalog(placeholder_fs, eawr::data::Profile::foc).value();
    const auto placeholder_economy = cp::prepare_corruption_economy(placeholder_fs, placeholder_catalog.catalog, baseline.second, baseline.first);
    expect(placeholder_economy && std::all_of(placeholder_economy.value().players.begin(), placeholder_economy.value().players.end(),
        [](const auto& player) { return !player.benefits; }), "AU-80/81 a placeholder retains the same false omission default");
}
// RGC-80/81: synthetic authored list using installed constructor inputs, without changing game files.
void unresolved_location() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: unresolved location requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto files = eawr::vfs::Vfs::mount(mounts).value();
    const auto loaded = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
    auto data = eawr::data::galactic::load_galactic_data(files, loaded.catalog).value();
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    auto source = *data.campaign("Sandbox_Equal_Footing_Rebel");
    const auto ship = std::find_if(source.starting_forces.begin(), source.starting_forces.end(), [&](const auto& record) {
        const auto* type = types.find(record.type);
        return record.faction == source.starting_active_player && type
            && std::find(type->behavior.begin(), type->behavior.end(), "DUMMY_STARSHIP") != type->behavior.end();
    });
    if (source.planets.size() < 2 || ship == source.starting_forces.end()) throw std::runtime_error("location fixture needs two planets and a ship");
    const auto force = *ship;
    const auto a = source.planets.front(), b = source.planets.back();
    const std::string missing = "Undefined_Campaign_Location";
    expect(!loaded.catalog.find(missing, eawr::data::Category::game_object), "fixture location is undefined");
    source.planets = {a, b}; source.locations = {a, missing, b}; source.trade_routes.clear();
    source.starting_forces = {{force.faction, a, force.type}, {force.faction, missing, force.type}, {force.faction, b, force.type}};
    source.special_case_production = {{force.faction, missing, "Undefined_Force_Type"}};
    source.home_locations = {{force.faction, a}};
    data.campaigns = {source};
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == source.starting_active_player;
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto plan = cp::plan_live_campaign_setup(files, data, types, source.name, options, "Normal_Default").value();
        expect(plan.locations().size() == 3 && plan.locations()[0].planet && !plan.locations()[1].planet
            && plan.locations()[2].planet && plan.galaxy().planets.size() == 2, "missing location retains its slot without a planet");
        expect(plan.forces().size() == 2 && plan.initial_placements().empty(), "missing location receives neither forces nor special placement");
        const auto services = cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default").value();
        const auto count = std::count_if(services.load_diagnostics.begin(), services.load_diagnostics.end(), [&](const auto& note) {
            return note.code == "campaign_unresolved_location" && note.severity == eawr::core::Severity::warning
                && note.message.find(missing) != std::string::npos;
        });
        expect(count == 1, "undefined location emits one load note naming the skipped entry");
        auto created = cp::CampaignRoot::create(plan, services);
        if (!created) throw std::runtime_error(eawr::core::format_diagnostic(created.error()));
        auto campaign = std::move(created).value();
        const auto setup = campaign.game()->galaxy().setup();
        expect(setup.planets.size() == 2 && setup.fleets.size() == 2, "both valid locations survive with their starting fleets");
        for (const auto& location : plan.locations()) if (location.planet)
            expect(std::count_if(setup.fleets.begin(), setup.fleets.end(), [&](const auto& fleet) {
                return fleet.orbit == location.planet->id && fleet.members.size() == 1;
            }) == 1, "one authored ship placed at each valid location before and after the missing entry");
        auto session = gc::GalacticSession::create(setup).value();
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (unsigned tick = 0; tick < 3; ++tick) hashes.push_back(session.step(executor).value().state_hash.get());
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "unresolved-location campaign is deterministic on 1/2/4/8 workers");
    }
}
// An omitted route control value uses the retail constructor default.
void omitted_route_control() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: route control requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto files = eawr::vfs::Vfs::mount(mounts).value();
    const auto loaded = eawr::data::load_catalog(files, eawr::data::Profile::foc).value();
    auto data = eawr::data::galactic::load_galactic_data(files, loaded.catalog).value();
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    const auto source = *data.campaign("Sandbox_Equal_Footing_Rebel");
    if (source.trade_routes.empty()) throw std::runtime_error("route control fixture requires a route");
    const auto route_name = source.trade_routes.front();
    const auto route = std::find_if(data.trade_routes.begin(), data.trade_routes.end(), [&](const auto& row) { return row.name == route_name; });
    if (route == data.trade_routes.end()) throw std::runtime_error("route control fixture route unavailable");
    route->political_control_gain.reset();
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == source.starting_active_player;
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto plan = cp::plan_live_campaign_setup(files, data, types, source.name, options, "Normal_Default").value();
    const auto services = cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default").value();
    expect(std::any_of(services.load_diagnostics.begin(), services.load_diagnostics.end(), [&](const auto& note) {
        return note.code == "campaign_route_control_default" && note.message.find(route_name) != std::string::npos;
    }), "omitted route gain emits a warning");
    const auto campaign = cp::CampaignRoot::create(plan, services).value();
    const auto& routes = campaign.game()->galaxy().setup().control->routes;
    const auto index = std::find(plan.route_names().begin(), plan.route_names().end(), route_name) - plan.route_names().begin();
    expect(index < static_cast<std::ptrdiff_t>(plan.galaxy().routes.size())
        && std::any_of(routes.begin(), routes.end(), [&](const auto& item) {
            return item.route == plan.galaxy().routes[static_cast<std::size_t>(index)].id && item.political_gain == eawr::sim::math::Fixed{};
        }), "omitted route gain loads as zero");
}
// WGCH-187: any other authored slicer style is forced back, so the live setup lists theft whatever the XML says.
void installed_slicer_style_is_forced(const std::vector<eawr::vfs::MountSpec>& mounts) {
    const auto base = eawr::vfs::Vfs::mount(mounts).value();
    const auto bytes = base.open("data/xml/namedherounits.xml").value();
    auto xml = std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const std::string opening = "<Slicer_Ability Name=\"R2D2_Slicer\">";
    const auto at = xml.find(opening);
    if (at == std::string::npos) throw std::runtime_error("the stock slicer is absent from the named hero file");
    xml.insert(at + opening.size(), "<Activation_Style>User_Input</Activation_Style>");
    // CTest's working directory is the build tree; retail and mod folders are read-only inputs.
    const auto directory = std::filesystem::current_path() / ("slicer-style-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{directory};
    std::filesystem::create_directories(directory / "xml");
    {
        std::ofstream out(directory / "xml" / "namedherounits.xml", std::ios::binary); out << xml;
        if (!out) throw std::runtime_error("slicer style overlay write failed");
    }
    auto layered = mounts;
    layered.insert(layered.begin(), {"slicer-style", directory, "data", {}});
    const auto fs = eawr::vfs::Vfs::mount(layered).value();
    const auto loaded = eawr::data::load_catalog(fs, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(fs, loaded.catalog).value();
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool human = faction.name == "Rebel";
        if (human) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
    const auto plan = cp::plan_live_campaign_setup(fs, data, types, "Sandbox_Equal_Footing_Rebel", options, "Normal_Default").value();
    auto services = cp::prepare_live_campaign_services(fs, loaded.catalog, data, types, plan, "Normal_Default").value();
    auto campaign = cp::CampaignRoot::create(plan, services).value();
    const auto& host = campaign.game()->galaxy().setup().ability_host;
    bool checked{};
    if (host) for (const auto& profile : host->profiles) if (profile.theft) {
        checked = true;
        expect(std::find(profile.ground_activated.begin(), profile.ground_activated.end(), gc::AbilityKind::technology_theft)
            != profile.ground_activated.end(), "WGCH-187: a slicer authored to another style stays ground-activated");
    }
    expect(checked, "the overlaid slicer reached the ability host");
}
template<class Profile> void check_removal_authoring(const Profile& profile, unsigned variant) {
    if constexpr (requires { profile.removal; }) {
        expect(bool(profile.removal), "named remove-corruption ability binds from stock XML");
        if (!profile.removal) return;
        const auto& ability = *profile.removal;
        const auto one = eawr::sim::math::Fixed::from_integer(1).value();
        expect(ability.name == (variant == 4 ? "MOD_FIRST" : variant == 3 ? "MOTHMA_REMOVE_CORRUPTION" : "AKBAR_REMOVE_CORRUPTION"), "removal retains authored routing identity");
        expect(ability.initially_enabled == (variant != 1) && ability.causes_despawn == (variant != 0 && variant != 4),
            "authored enabled and consumption flags reach the live removal profile");
        expect(ability.cost_multiplier == (variant == 4 ? eawr::sim::math::Fixed::from_integer(3).value()
                : variant == 1 ? eawr::sim::math::Fixed::from_ratio(1, 4).value() : one)
            && ability.seconds == (variant == 4 ? eawr::sim::math::Fixed::from_integer(4).value() : variant == 1 ? eawr::sim::math::Fixed::from_ratio(1, 2).value()
                : eawr::sim::math::Fixed::from_integer(10).value()), "removal numeric authoring and validation defaults reach the consumer");
        expect(ability.activation_sfx == (variant == 4 ? "Mod_First_Cue" : variant == 0 ? "" : "Mod_Removal_Cue"), "authored activation event is retained exactly");
    } else expect(false, "main lacks the named remove-corruption binding");
    const bool ground = std::find(profile.ground_activated.begin(), profile.ground_activated.end(), static_cast<gc::AbilityKind>(9))
        != profile.ground_activated.end();
    expect(ground == (variant != 1), "removal activation style controls ground-deployment membership");
}
void installed_removal_authoring() {
    const auto checked = []<class T>(eawr::core::Result<T> result, std::string_view stage) {
        if (!result) throw std::runtime_error(std::string(stage) + ": " + eawr::core::format_diagnostic(result.error()));
        return std::move(result).value();
    };
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: removal authoring requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(checked(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data"), "resolve removal game mount").mount);
    const auto base = checked(eawr::vfs::Vfs::mount(mounts), "mount removal base");
    const auto bytes = checked(base.open("data/xml/namedherounits.xml"), "open removal stock XML");
    const std::string original(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const std::string opening = "<Remove_Corruption_Ability Name=\"Akbar_Remove_Corruption\">";
    const auto begin = original.find(opening), end = original.find("</Remove_Corruption_Ability>", begin);
    if (begin == std::string::npos || end == std::string::npos) throw std::runtime_error("stock removal fixture ability missing");
    for (unsigned variant = 0; variant < 9; ++variant) {
        auto xml = original;
        std::string body = variant == 1 ? "<Activation_Style>User_Input</Activation_Style>" : "<Activation_Style>Ground_Activated</Activation_Style>";
        if (variant) body += std::string("<Initially_Enabled>") + (variant == 1 ? "No" : "Yes")
            + "</Initially_Enabled><Causes_Despawn>Yes</Causes_Despawn><Corruption_Removal_Cost_Multiplier>"
            + (variant == 1 ? "0.25" : "-1") + "</Corruption_Removal_Cost_Multiplier><Corruption_Removal_Time_In_Secs>"
            + (variant == 1 ? "0.5" : "0") + "</Corruption_Removal_Time_In_Secs><SFXEvent_Activate>Mod_Removal_Cue</SFXEvent_Activate>";
        xml.replace(begin + opening.size(), end - begin - opening.size(), body);
        if (variant == 3 || variant == 4) {
            xml.replace(begin, opening.size(), variant == 3
                ? "<Remove_Corruption_Ability Name=\"Mothma_Remove_Corruption\">"
                : "<Remove_Corruption_Ability Name=\"Mod_Second_Unlisted\">");
            xml.insert(begin, "<Remove_Corruption_Ability Name=\"Mod_First\">"
                "<Activation_Style>Ground_Activated</Activation_Style>"
                "<Corruption_Removal_Cost_Multiplier>3</Corruption_Removal_Cost_Multiplier>"
                "<Corruption_Removal_Time_In_Secs>4</Corruption_Removal_Time_In_Secs>"
                "<SFXEvent_Activate>Mod_First_Cue</SFXEvent_Activate></Remove_Corruption_Ability>");
        }
        const auto directory = std::filesystem::current_path() / ("removal-authoring-"
            + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{directory};
        std::filesystem::create_directories(directory / "xml");
        { std::ofstream out(directory / "xml" / "namedherounits.xml", std::ios::binary); out << xml; if (!out) throw std::runtime_error("removal overlay write failed"); }
        auto layered = mounts; layered.insert(layered.begin(), {"removal-authoring", directory, "data", {}});
        const auto fs = checked(eawr::vfs::Vfs::mount(layered), "mount removal overlay");
        const auto loaded = checked(eawr::data::load_catalog(fs, eawr::data::Profile::foc), "load removal catalog");
        auto data = checked(eawr::data::galactic::load_galactic_data(fs, loaded.catalog), "load removal campaign data");
        const auto types = eawr::units::galactic_type_table(loaded.catalog);
        const auto source = std::find_if(data.campaigns.begin(), data.campaigns.end(),
            [](const auto& row) { return row.name == "Sandbox_Equal_Footing_Rebel"; });
        if (source == data.campaigns.end()) throw std::runtime_error("removal fixture campaign missing");
        const auto site = std::find_if(source->starting_forces.begin(), source->starting_forces.end(),
            [](const auto& row) { return row.faction == "Rebel"; });
        if (site == source->starting_forces.end()) throw std::runtime_error("removal fixture Rebel site missing");
        // Reach the hero through its authored company, as retail starting rosters do.
        // The contained HeroUnit itself has no strategic placement behaviour.
        const auto location = site->location;
        source->starting_forces.push_back({"Rebel", location, "Commander_Akbar_Team"});
        cp::CampaignSetupOptions options; options.seed = 42;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool human = faction.name == "Rebel";
            if (human) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
        }
        std::vector<std::string> names;
        for (const auto& type : types.types) names.push_back(type.name);
        std::sort(names.begin(), names.end());
        for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
        const auto plan = checked(cp::plan_live_campaign_setup(fs, data, types, "Sandbox_Equal_Footing_Rebel", options, "Normal_Default"), "plan removal campaign variant " + std::to_string(variant));
        auto removal_catalog = loaded.catalog;
        if (variant >= 5) {
            std::vector<eawr::data::ValueOverride> base_costs;
            for (const auto& location_row : plan.locations()) if (location_row.planet) {
                std::vector<std::string> values;
                if (variant != 5) values.push_back(variant == 6 ? "" : variant == 7 ? "37.5" : "0");
                base_costs.push_back({location_row.original_type, "Planet_Corruption_Removal_Base_Cost", std::move(values)});
            }
            removal_catalog = checked(eawr::data::with_overrides(loaded.catalog, base_costs), "override removal planet costs");
        }
        auto services = checked(cp::prepare_live_campaign_services(fs, removal_catalog, data, types, plan, "Normal_Default"), "prepare removal services variant " + std::to_string(variant));
        auto campaign = checked(cp::CampaignRoot::create(plan, services), "create removal campaign variant " + std::to_string(variant));
        const auto& host = *campaign.game()->galaxy().setup().ability_host;
        if (variant >= 5) {
            const auto expected_cost = variant <= 6 ? eawr::sim::math::Fixed::from_integer(2000).value()
                : variant == 7 ? eawr::sim::math::Fixed::from_ratio(75, 2).value() : eawr::sim::math::Fixed{};
            expect(!host.corruption_planets.empty() && std::all_of(host.corruption_planets.begin(), host.corruption_planets.end(),
                [&](const auto& row) { return row.removal_base_cost == expected_cost; }),
                "planet removal base cost uses retail2000 on omission/empty and retains fractional/zero authored overrides");
        }
        const auto name = std::find(names.begin(), names.end(), "Commander_Akbar");
        expect(name != names.end(), "stock removal bearer type is registered");
        const auto id = static_cast<gc::TypeId>(name - names.begin()) + 1;
        const auto profile = std::find_if(host.profiles.begin(), host.profiles.end(), [&](const auto& row) { return row.type == id; });
        expect(profile != host.profiles.end(), "stock removal bearer has a live ability profile");
        if (profile != host.profiles.end()) check_removal_authoring(*profile, variant);
    }
}
// Owner 11-05 (#5507): the offer list a Rebel slicer gets on an Underworld planet at tech 2 and 3, from the
// installed data through the host's own candidate function (the one prepare_theft iterates). The count is what
// the viewer's twelve buttons must hold (WGCH-188).
void installed_steal_offers() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: steal offers require EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto fs = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto catalog = eawr::data::load_catalog(*fs, eawr::data::Profile::foc).value();
    const auto data = eawr::data::galactic::load_galactic_data(*fs, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    bool rebel_seen{};
    for (const auto& source : data.campaigns) {
        if (source.name != "Sandbox_Equal_Footing_Rebel") continue;
        cp::CampaignSetupOptions options; options.seed = 42;
        std::map<std::string, gc::PlayerId> ids;
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            ids[faction.name] = id;
            options.players.push_back({{id, id, 0}, faction.name, true});
            const bool human = faction.name == source.starting_active_player;
            if (human) options.solo_reference_human = id;
            if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
                human ? gc::SeatKind::human : gc::SeatKind::ai, id, true, human ? id : 0});
        }
        for (const auto& name : names) options.types.push_back({options.types.size() + 1, name});
        const auto credits = std::find_if(source.starting_credits.begin(), source.starting_credits.end(),
            [&](const auto& row) { return row.faction == source.starting_active_player; });
        if (credits == source.starting_credits.end()) throw std::runtime_error("missing authored test credits");
        for (const std::int64_t level : {2, 3}) {
            options.custom = cp::CampaignCustomOptions{credits->value, level, 5, true};
            auto planned = cp::plan_live_campaign_setup(*fs, data, types, source.name, options, "Normal_Default").value();
            auto services = cp::prepare_live_campaign_services(*fs, catalog.catalog, data, types, planned, "Normal_Default").value();
            auto campaign = cp::CampaignRoot::create(planned, services).value();
            const auto& setup = campaign.game()->galaxy().setup();
            expect(setup.ability_host && setup.production && setup.player_economy, "stock setup carries theft host, production and economy");
            if (!setup.ability_host || !setup.production || !setup.player_economy) continue;
            const auto rebel = ids.at("Rebel");
            const auto player = std::find_if(setup.production->players.begin(), setup.production->players.end(),
                [&](const auto& row) { return row.player == rebel; });
            const auto account = std::find_if(setup.player_economy->players.begin(), setup.player_economy->players.end(),
                [&](const auto& row) { return row.player == rebel; });
            expect(player != setup.production->players.end() && account != setup.player_economy->players.end(), "Rebel player exists");
            if (player == setup.production->players.end() || account == setup.player_economy->players.end()) continue;
            const auto offered = gc::theft_offer_candidates(*setup.ability_host, *setup.production, *player, rebel, account->current_tech);
            std::cout << "steal-offers " << source.name << " level=" << level << " current_tech=" << account->current_tech
                << " registered=" << setup.ability_host->technologies.size() << " offered=" << offered.size() << '\n';
            expect(!offered.empty(), "a Rebel slicer is offered technologies at tech 2 and 3");
            // Stops B and C of the drop path (#5507), from the same stock setup: which hero types carry an enabled
            // theft service, and whether an Underworld-owned planet is a legal target for a Rebel actor.
            for (const auto& profile : setup.ability_host->profiles)
                if (profile.theft) std::cout << "steal-profile type=" << (profile.type >= 1 && profile.type <= names.size() ? names[profile.type - 1] : std::string("?"))
                    << " initially_enabled=" << profile.theft->initially_enabled << " level=" << level << '\n';
            for (const auto& profile : setup.ability_host->profiles) if (profile.theft)
                expect(std::find(profile.ground_activated.begin(), profile.ground_activated.end(), gc::AbilityKind::technology_theft)
                    != profile.ground_activated.end(), "WGCH-187: the stock slicer authors no style and is ground-activated");
            // #6120: the stock neutralize abilities author no style either, so Boba Fett and the other bounty hunters are
            // ground-activated and a human's drop on a planet slot reaches the host.
            bool neutralizers = false;
            for (const auto& profile : setup.ability_host->profiles) if (profile.neutralize) {
                neutralizers = true;
                expect(std::find(profile.ground_activated.begin(), profile.ground_activated.end(), gc::AbilityKind::hero_neutralization)
                    != profile.ground_activated.end(), "WGCH-187: the stock neutralize abilities author no style and are ground-activated");
            }
            expect(neutralizers, "the stock setup carries neutralizing heroes");
            const auto underworld = ids.at("Underworld");
            bool allied = false;
            if (setup.control) for (const auto& relation : setup.control->relations)
                if ((relation.player == rebel && relation.other == underworld) || (relation.player == underworld && relation.other == rebel))
                    allied |= relation.allied;
            bool underworld_playable = false;
            if (setup.economy_corruption) for (const auto& row : setup.economy_corruption->players)
                if (row.player == underworld) underworld_playable = row.playable;
            std::size_t underworld_planets = 0;
            if (setup.control) for (std::size_t i = 0; i < setup.control->state.size(); ++i)
                if (setup.control->state[i].current_player == underworld) ++underworld_planets;
            std::cout << "steal-target level=" << level << " underworld_planets=" << underworld_planets
                << " underworld_playable=" << underworld_playable << " rebel_underworld_allied=" << allied << '\n';
            rebel_seen = true;
        }
    }
    expect(rebel_seen, "stock Rebel steal offers were counted");
    installed_slicer_style_is_forced(mounts);
}
// WST-03/53: plot Lua and its shared values run even when the campaign selects no AI controller.
void installed_story_without_ai() {
    const auto root = game_root();
    if (!root) { eawr::testing::skip_installed("SKIPPED: story-only campaign requires EAWR_EAW_GAME_ROOT\n", 0, std::cout); return; }
    const auto dir = std::filesystem::temp_directory_path() / ("story-no-ai-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [&](const std::filesystem::path& path, std::string_view text) {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream file(path, std::ios::binary); file << text;
        if (!file) throw std::runtime_error("cannot write story-only fixture");
    };
    struct Cleanup { std::filesystem::path path; ~Cleanup() { eawr::testing::remove_temp_directory(path); } } cleanup{dir};
    write(dir / "xml/RevisedAutoResolve.xml", "<broken");
    write(dir / "xml/conquests/no_ai_plots.xml", R"(<Story_Mode_Plots>
        <Lua_Script>NoAIWriter</Lua_Script><Active_Plot>Conquests\no_ai_writer.xml</Active_Plot>
        <Lua_Script>NoAIReader</Lua_Script><Active_Plot>Conquests\no_ai_reader.xml</Active_Plot>
        </Story_Mode_Plots>)");
    write(dir / "xml/conquests/no_ai_writer.xml", "<Story/>");
    write(dir / "xml/conquests/no_ai_reader.xml", "<Story/>");
    write(dir / "scripts/story/noaiwriter.lua", R"(ServiceRate = 0
function Base_Definitions() end
function main()
    GlobalValue.Set("story_no_ai_probe", 17)
    while true do coroutine.yield(true) end
end
)");
    write(dir / "scripts/story/noaireader.lua", R"(ServiceRate = 0
function Base_Definitions() end
function main()
    while true do Seen = GlobalValue.Get("story_no_ai_probe"); coroutine.yield(true) end
end
)");
    std::vector<eawr::vfs::MountSpec> mounts;
    mounts.push_back({"story-no-ai", dir, "data", {}});
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data").value().mount);
    const auto fs = std::make_shared<const eawr::vfs::Vfs>(eawr::vfs::Vfs::mount(mounts).value());
    const auto catalog = eawr::data::load_catalog(*fs, eawr::data::Profile::foc).value();
    auto data = eawr::data::galactic::load_galactic_data(*fs, catalog.catalog).value();
    const auto types = eawr::units::galactic_type_table(catalog.catalog);
    const std::string name = "Sandbox_Equal_Footing_Rebel";
    auto campaign = std::find_if(data.campaigns.begin(), data.campaigns.end(), [&](const auto& row) { return row.name == name; });
    if (campaign == data.campaigns.end()) throw std::runtime_error("story-only fixture campaign missing");
    campaign->ai_player_control.clear(); campaign->story_names.clear();
    campaign->rebel_story_name = "Conquests\\no_ai_plots.xml";
    campaign->empire_story_name.clear(); campaign->underworld_story_name.clear();
    cp::CampaignSetupOptions options; options.seed = 42;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        options.players.push_back({{id, id, 0}, faction.name, true});
        const bool local = faction.name == campaign->starting_active_player;
        if (local) options.solo_reference_human = id;
        if (!faction.is_neutral.value_or(false)) options.seats.push_back({gc::SeatId{id}, id,
            local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& type : names) options.types.push_back({options.types.size() + 1, type});
    auto plan = cp::plan_live_campaign_setup(*fs, data, types, name, options, "Normal_Default");
    if (!plan) throw std::runtime_error(eawr::core::format_diagnostic(plan.error()));
    const auto prepare = [&](bool enabled, std::span<const std::uint8_t> bytes = {}) {
        auto value = eawr::platform::PreparedLiveCampaign::from_plan(fs, catalog.catalog, data, types,
            plan.value(), "Normal_Default", enabled, {300, 1, 3, 3, 300, 1}, false, bytes);
        if (!value) throw std::runtime_error(eawr::core::format_diagnostic(value.error()));
        return std::move(value).value();
    };
    {
        auto modern = options;
        modern.auto_resolve_selection.solver = gc::AutoResolveSolverId::modern;
        modern.auto_resolve_selection.fingerprint = 42;
        const auto saved_plan = cp::plan_live_campaign_setup(*fs, data, types, name, modern, "Normal_Default").value();
        auto original = eawr::platform::PreparedLiveCampaign::from_plan(fs, catalog.catalog, data, types,
            saved_plan, "Normal_Default", false).value();
        auto& game = eawr::platform::AgreedCampaignAccess::session(*original);
        const auto saved = eawr::checkpoint::save_game_checkpoint(game, eawr::checkpoint::game_identities(game.galaxy().setup())).value();
        auto restored = eawr::platform::PreparedLiveCampaign::from_plan(fs, catalog.catalog, data, types,
            saved_plan, "Normal_Default", false, {300, 1, 3, 3, 300, 1}, false, saved).value();
        const auto notes = eawr::platform::AgreedCampaignAccess::load_notes(*restored);
        expect(std::count_if(notes.begin(), notes.end(), [](const auto& note) {
            return note.message.find("RevisedAutoResolve.xml differs") != std::string::npos;
        }) == 1, "solo restore accepts changed tuning and reports it once");
    }
    const auto check_seen = [](cp::GameSession& game) {
        const auto* host = game.galactic_scripts();
        expect(host != nullptr, "no-AI campaign installs a script host");
        if (!host) return;
        auto& scripts = game.galactic_scripts()->story_scheduler();
        const auto value = scripts.read_global(cp::first_story_script_instance + 2, "Seen");
        const auto* number = value && value.value() ? std::get_if<eawr::script::numeric::LuaNumber>(&value.value()->data) : nullptr;
        expect(number && static_cast<std::int32_t>(*number) == 17, "second story instance reads the shared value");
    };
    // The disabled path produces the shape of an older no-AI save with no story owner.
    std::cerr << "story-only fixture: preparing legacy save\n";
    auto old = prepare(false);
    auto& old_game = eawr::platform::AgreedCampaignAccess::session(*old);
    const eawr::sim::InlineExecutor inline_executor;
    for (int i = 0; i < 4; ++i) if (!old_game.step(inline_executor)) throw std::runtime_error("old no-AI step failed");
    const auto old_ids = eawr::checkpoint::game_identities(old_game.galaxy().setup());
    const auto old_save = eawr::checkpoint::save_game_checkpoint(old_game, old_ids).value();
    std::cerr << "story-only fixture: restoring legacy directly\n";
    auto old_restored = prepare(true, old_save);
    expect(eawr::platform::AgreedCampaignAccess::session(*old_restored).state_sha256() == old_game.state_sha256(),
        "older no-AI save restores through its original empty-story path");
    std::cerr << "story-only fixture: legacy restored; checking optional factory fallback\n";
    {
        // An omitted constant keeps the code default (WGC-02), so the factory is made to fail with a value the policy
        // reader cannot read. The XML loader skips such placeholders; only data built here carries one.
        auto bad_fog = data;
        for (auto& row : bad_fog.constants)
            if (row.tag == "AIUsesFogOfWarGalactic") row.text = "TBD";
        expect(bad_fog.constant("AIUsesFogOfWarGalactic") && bad_fog.constant("AIUsesFogOfWarGalactic")->text == "TBD",
            "the legacy fallback fixture breaks the optional runtime input");
        auto old_without_factory = eawr::platform::PreparedLiveCampaign::from_plan(fs, catalog.catalog, bad_fog, types,
            plan.value(), "Normal_Default", true, {300, 1, 3, 3, 300, 1}, false, old_save);
        if (!old_without_factory) throw std::runtime_error(eawr::core::format_diagnostic(old_without_factory.error()));
        expect(eawr::platform::AgreedCampaignAccess::session(*old_without_factory.value()).state_sha256() == old_game.state_sha256(),
            "legacy save still loads if an optional future story factory cannot be prepared");
        expect(std::any_of(old_without_factory.value()->native_ai_diagnostics().begin(),
            old_without_factory.value()->native_ai_diagnostics().end(), [](const auto& note) {
                return note.find("story-only future restore unavailable") != std::string::npos;
            }), "legacy fallback reports the unavailable future story factory");
        old_without_factory.value().reset();
        auto fresh_without_factory = eawr::platform::PreparedLiveCampaign::from_plan(fs, catalog.catalog, bad_fog, types,
            plan.value(), "Normal_Default", true, {300, 1, 3, 3, 300, 1}, false);
        // The no-AI campaign started before story scripts were hosted for it: AI-only data it never needed must not refuse
        // it now. It starts as before (no story owner, no AI) and says that its story scripts are not started.
        if (!fresh_without_factory) throw std::runtime_error(eawr::core::format_diagnostic(fresh_without_factory.error()));
        expect(!fresh_without_factory.value()->native_ai_installed(), "a fresh no-AI start without its runtime input keeps no AI owner");
        expect(std::any_of(fresh_without_factory.value()->native_ai_diagnostics().begin(),
            fresh_without_factory.value()->native_ai_diagnostics().end(), [](const auto& note) {
                return note.find("story scripts not started") != std::string::npos;
            }), "a fresh no-AI start without its runtime input reports that its story scripts are not started");
        auto& fresh_game = eawr::platform::AgreedCampaignAccess::session(*fresh_without_factory.value());
        for (int i = 0; i < 4; ++i)
            expect(static_cast<bool>(fresh_game.step(inline_executor)), "a fresh no-AI start without its runtime input keeps running");
        expect(fresh_game.completed_tick() == 4, "a fresh no-AI start without its runtime input advances");
    }
    std::cerr << "story-only fixture: optional factory fallback checked\n";
    // Load Game first creates a fresh live owner, then prepares a save on it.
    // Exercise that path too: its fresh story runtime must not select the wrong
    // scheduler for a checkpoint produced before story-only mode existed.
    const auto save_dir = (dir / "saves").string();
    if (auto written = eawr::platform::save_detail::write(save_dir, "old", old_save, false); !written)
        throw std::runtime_error(eawr::core::format_diagnostic(written.error()));
    eawr::platform::LiveGameSession::Options live_options;
    live_options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    live_options.saves.directory = save_dir;
    unsigned broken_notes{};
    live_options.load_note_sink = [&](std::span<const eawr::core::LoadNote> notes) {
        for (const auto& note : notes)
            if (note.file == "data/xml/revisedautoresolve.xml" && note.tag == "XML") ++broken_notes;
    };
    auto live = eawr::platform::LiveGameSession::start(prepare(true), live_options).value();
    expect(broken_notes == 1, "original solo startup publishes a broken tuning file once");
    auto player_loaded = live->prepare_load("old");
    if (!player_loaded) throw std::runtime_error(eawr::core::format_diagnostic(player_loaded.error()));
    auto loaded = live->prepare_load("old", false);
    if (!loaded) throw std::runtime_error(eawr::core::format_diagnostic(loaded.error()));
    expect(loaded.value()->state_sha256() == old_game.state_sha256(),
        "live Load Game restores an older no-AI checkpoint with its original scheduler");
    // A prepared load is consumed by its start, and `loaded` is started again below.
    auto noted = live->prepare_load("old", false);
    if (!noted) throw std::runtime_error(eawr::core::format_diagnostic(noted.error()));
    live->stop();
    broken_notes = 0;
    auto restored_owner = eawr::platform::LiveGameSession::start(std::move(noted).value(), live_options).value();
    expect(broken_notes == 1, "original solo Load Game publishes a broken tuning file once");
    restored_owner->stop();
    live_options.load_note_sink = {};
    auto newer = prepare(true);
    auto& newer_game = eawr::platform::AgreedCampaignAccess::session(*newer);
    for (int i = 0; i < 4; ++i) if (!newer_game.step(inline_executor)) throw std::runtime_error("new story-only step failed");
    const auto new_save = eawr::checkpoint::save_game_checkpoint(newer_game, old_ids).value();
    if (auto written = eawr::platform::save_detail::write(save_dir, "new", new_save, false); !written)
        throw std::runtime_error(eawr::core::format_diagnostic(written.error()));
    // The lobby can construct the prepared owner directly from the legacy
    // checkpoint, without first making a fresh live owner. It must still be
    // able to load a later checkpoint that does contain the story runtime.
    std::cerr << "story-only fixture: checking direct legacy-to-newer load\n";
    class HeldDriver final : public eawr::platform::LiveGameStepDriver {
        eawr::core::Result<std::optional<cp::GameTick>> step(eawr::platform::LiveGameStepContext&,
            std::span<const eawr::platform::LiveGameOrder>, std::uint64_t) override {
            return eawr::core::Result<std::optional<cp::GameTick>>::success(std::nullopt);
        }
    };
    auto direct_owner = std::shared_ptr<eawr::platform::PreparedLiveCampaign>(std::move(old_restored));
    auto agreement = std::make_shared<eawr::platform::PreparedLiveAgreement>();
    auto& direct_game = eawr::platform::AgreedCampaignAccess::session(*direct_owner);
    agreement->session = std::shared_ptr<cp::GameSession>(direct_owner, &direct_game);
    agreement->initial_tick = direct_game.completed_tick();
    auto direct_options = live_options;
    direct_options.services = direct_owner->services();
    direct_options.step_driver = std::make_shared<HeldDriver>();
    auto direct_old_start = eawr::platform::LiveGameSession::start(std::move(agreement), direct_options);
    if (!direct_old_start) throw std::runtime_error(eawr::core::format_diagnostic(direct_old_start.error()));
    auto direct_old_live = std::move(direct_old_start).value();
    auto direct_player_reloaded = direct_old_live->prepare_load("new");
    if (!direct_player_reloaded) throw std::runtime_error(eawr::core::format_diagnostic(direct_player_reloaded.error()));
    direct_player_reloaded.value().reset();
    auto direct_reloaded = direct_old_live->prepare_load("new", false);
    if (!direct_reloaded) throw std::runtime_error(eawr::core::format_diagnostic(direct_reloaded.error()));
    expect(direct_reloaded.value()->state_sha256() == newer_game.state_sha256(),
        "a directly prepared legacy checkpoint can load a newer story-only checkpoint");
    direct_old_live->stop();
    auto direct_new_start = eawr::platform::LiveGameSession::start(std::move(direct_reloaded).value(), live_options);
    if (!direct_new_start) throw std::runtime_error(eawr::core::format_diagnostic(direct_new_start.error()));
    auto direct_new_live = std::move(direct_new_start).value();
    auto direct_legacy_again = direct_new_live->prepare_load("old", false);
    if (!direct_legacy_again) throw std::runtime_error(eawr::core::format_diagnostic(direct_legacy_again.error()));
    expect(direct_legacy_again.value()->state_sha256() == old_game.state_sha256(),
        "a newer restore retains the original legacy scheduler for a later old checkpoint");
    direct_new_live->stop();
    auto old_live = eawr::platform::LiveGameSession::start(std::move(loaded).value(), live_options).value();
    auto player_reloaded = old_live->prepare_load("new");
    if (!player_reloaded) throw std::runtime_error(eawr::core::format_diagnostic(player_reloaded.error()));
    auto reloaded = old_live->prepare_load("new", false);
    if (!reloaded) throw std::runtime_error(eawr::core::format_diagnostic(reloaded.error()));
    expect(reloaded.value()->state_sha256() == newer_game.state_sha256(),
        "a legacy restore retains the factory needed to load a newer story-only checkpoint");
    old_live->stop();
    std::vector<std::string> reference;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        auto fresh = prepare(true);
        expect(fresh->native_ai_players().empty(), "story-only runtime creates no AI controllers");
        expect(!fresh->native_ai_installed(), "story-only state owner does not report AI controllers");
        auto& game = eawr::platform::AgreedCampaignAccess::session(*fresh);
        const auto initial_ids = eawr::checkpoint::game_identities(game.galaxy().setup());
        const auto before = game.galaxy().snapshot();
        if (!before || !before->player_economy()) throw std::runtime_error("handoff needs player economy");
        const auto accounts = before->player_economy()->players;
        if (!fresh->apply_handoff_starting_tech(3)) throw std::runtime_error("handoff tech failed");
        const auto after = game.galaxy().snapshot();
        if (!after || !after->player_economy()) throw std::runtime_error("handoff lost player economy");
        expect(after->player_economy()->players.size() == accounts.size(), "handoff preserves the player list");
        for (const auto& account : accounts) {
            const auto& rows = after->player_economy()->players;
            const auto found = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.player == account.player; });
            expect(found != rows.end() && found->current_tech == std::min<std::int64_t>(3, account.maximum_tech)
                && found->maximum_tech == account.maximum_tech, "handoff applies bounded tech to every player");
        }
        expect(eawr::checkpoint::game_identities(game.galaxy().setup()) == initial_ids, "handoff keeps checkpoint identities");
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> hashes;
        for (int i = 0; i < 40; ++i) {
            auto step = game.step(executor);
            if (!step) throw std::runtime_error(eawr::core::format_diagnostic(step.error()));
            hashes.push_back(step.value().state_hash.get());
        }
        check_seen(game);
        expect(!fresh->apply_handoff_starting_tech(2), "handoff tech is refused after the first tick");
        const auto ids = eawr::checkpoint::game_identities(game.galaxy().setup());
        const auto saved = eawr::checkpoint::save_game_checkpoint(game, ids).value();
        auto restored = prepare(true, saved);
        auto& copy = eawr::platform::AgreedCampaignAccess::session(*restored);
        expect(copy.state_sha256() == game.state_sha256(), "story-only save restores the same state");
        for (int i = 0; i < 40; ++i) {
            auto a = game.step(executor); auto b = copy.step(executor);
            if (!a || !b) throw std::runtime_error("story-only continuation failed");
            expect(a.value().state_hash.get() == b.value().state_hash.get(), "shared values survive save and restore");
        }
        check_seen(copy);
        if (workers == 1) reference = std::move(hashes);
        else expect(hashes == reference, "story-only run is equal on 1/2/4/8 workers");
    }
}

} // namespace
int main(int argc, const char* const argv[]) {
#if defined(_MSC_VER)
    expect(_putenv_s("EAWR_VERIFY_GALACTIC_HASH", "1") == 0, "installed galactic hash verifier enabled");
#else
    expect(setenv("EAWR_VERIFY_GALACTIC_HASH", "1", 1) == 0, "installed galactic hash verifier enabled");
#endif
    try {
        galactic_queue_cap_constant();
        if (argc == 2 && (std::string_view(argv[1]) == "--mp-heroes-tarkin"
                || std::string_view(argv[1]) == "--mp-hero-protection-live"
                || std::string_view(argv[1]) == "--authored-protection-source"
                || std::string_view(argv[1]) == "--solo-protection-sources"
                || std::string_view(argv[1]) == "--all-mp-protection-sources")) installed(false, false, argv[1]);
        else if (argc == 2 && std::string_view(argv[1]) == "--story-without-ai") installed_story_without_ai();
        else if (argc == 2 && std::string_view(argv[1]) == "--guard-load-notes") installed_guard_load_notes();
        else if (argc == 2 && std::string_view(argv[1]) == "--production-load-notes") installed_guard_load_notes(true);
        else if (argc == 2 && std::string_view(argv[1]) == "--unresolved-location") { unresolved_location(); omitted_route_control(); }
        else if (argc == 2 && std::string_view(argv[1]) == "--retail-production-numbers") installed_retail_production_numbers();
        else if (argc == 2 && std::string_view(argv[1]) == "--origin-starbases") installed_origin_starbases();
        else if (argc == 2 && std::string_view(argv[1]) == "--start-owners") installed_start_owners();
        else if (argc == 2 && std::string_view(argv[1]) == "--start-owner-order") start_owner_order();
        else if (argc == 2 && std::string_view(argv[1]) == "--build-tab-notes") {
            unoffered_build_tab_notes(); required_planets_with_sabotage_times(); equal_planets_share_their_offers();
        }
        else if (argc == 2 && std::string_view(argv[1]) == "--native-ai-restore-matrix") {
            // Where does the restore start to refuse, and does the single-player shape refuse too?
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Underworld", 300, true);
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Underworld", 1500, true);
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Underworld", 1500, false);
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Underworld", 4100, false);
        }
        else if (argc == 2 && std::string_view(argv[1]) == "--coop-native-ai-restore-live") {
            // The shape of the #6388 rig save: Empire, two humans, three AI factions, stepped on worker threads, saved at tick 5582.
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Empire", 5582, true, 4, {2000, 3500, 4600});
        }
        else if (argc == 2 && std::string_view(argv[1]) == "--coop-native-ai-restore") {
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Underworld", 4100);
            installed_coop_native_ai_restore("Sandbox_Equal_Footing_Empire", 4100);
        }
        else if (argc == 2 && std::string_view(argv[1]) == "--starting-tech") installed_starting_levels();
        else if (argc == 2 && std::string_view(argv[1]) == "--accepted-starting-tech") installed_starting_levels(true);
        else if (argc == 2 && std::string_view(argv[1]) == "--unscouted-intel") installed_unscouted_intel();
        else if (argc == 2 && std::string_view(argv[1]) == "--steal-offers") installed_steal_offers();
        else if (argc == 2 && std::string_view(argv[1]) == "--removal-authoring") installed_removal_authoring();
        else installed(argc == 2 && std::string_view(argv[1]) == "--production-domains",
            argc == 2 && std::string_view(argv[1]) == "--structure-slots");
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
