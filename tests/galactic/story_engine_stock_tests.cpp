#include "../support/env.hpp"
#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "eawr/campaign/galactic_world_immediate_host.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/story_plots.hpp"
#include "eawr/campaign/story_rewards_live.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/sim/galactic/corruption_model.hpp"
#include "eawr/sim/galactic/replay.hpp"
#include "eawr/units/unit_tables_galactic.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// #683 on the installed Equal Footing campaign (WGS-07): the plots load for each active player, the events fire in
// the expected order, their heroes, unique units and unlocks appear in the galaxy (part 2: WST-40/41/64), and the
// plot state is equal on 1/2/4/8 workers.
namespace {
namespace st = eawr::sim::galactic::story;
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
using eawr::testing::must;
using galactic_test::expect;
using Names = std::vector<std::string>;

constexpr std::string_view campaign_name = "Sandbox_Equal_Footing_Underworld";

struct Installed {
    std::shared_ptr<const eawr::vfs::Vfs> files;
    eawr::data::LoadResult loaded;
    eawr::data::galactic::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::CampaignSetupOptions options;
    std::string campaign;
    static std::shared_ptr<const eawr::vfs::Vfs> mount() {
        const auto root = eawr::testing::game_root();
        if (!root) throw std::runtime_error("story engine stock tests need EAWR_EAW_GAME_ROOT");
        std::vector<eawr::vfs::MountSpec> mounts;
        for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
            mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
        return std::make_shared<const eawr::vfs::Vfs>(must(eawr::vfs::Vfs::mount(mounts)));
    }
    explicit Installed(std::string_view name = campaign_name) : files(mount()), loaded(must(eawr::data::load_catalog(*files, eawr::data::Profile::foc))),
        data(must(eawr::data::galactic::load_galactic_data(*files, loaded.catalog))),
        types(eawr::units::galactic_type_table(loaded.catalog)), campaign(name) {
        const auto* source = data.campaign(campaign);
        if (!source) throw std::runtime_error("installed campaign " + campaign + " missing");
        options.seed = 42;
        for (const auto& faction : data.factions) { // the viewer's layout: every faction a seat, one human
            const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
            const bool local = faction.name == source->starting_active_player;
            options.players.push_back({{id, id, 0}, faction.name, true});
            options.seats.push_back({gc::SeatId{id}, id, local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
            if (local) options.solo_reference_human = id;
        }
        std::vector<std::string> originals;
        for (const auto& type : types.types) originals.push_back(type.name);
        std::sort(originals.begin(), originals.end());
        for (const auto& name : originals) options.types.push_back({options.types.size() + 1, name});
    }
    [[nodiscard]] cp::CampaignSetupPlan plan() const {
        return must(cp::plan_live_campaign_setup(*files, data, types, campaign, options, "Normal_Default"));
    }
    [[nodiscard]] gc::PlayerId player_of(const cp::CampaignSetupPlan& plan, std::string_view faction) const {
        for (const auto& binding : plan.player_bindings()) if (binding.faction == faction) return binding.player.player_id;
        throw std::runtime_error("no such player");
    }
};
// The first reward parameter of each record: the unit or hero a plot grants.
Names granted(const std::vector<st::Triggered>& rows) {
    Names out;
    for (const auto& row : rows) out.push_back(row.reward_params[0].empty() ? row.event : row.reward_params[0].front());
    return out;
}
// expect() that prints what came out when it differs.
void expect_granted(const std::vector<st::Triggered>& rows, const Names& wanted, std::string_view message) {
    const auto actual = granted(rows);
    if (actual != wanted) {
        std::cerr << "actual:";
        for (const auto& name : actual) std::cerr << ' ' << name;
        std::cerr << std::endl;
    }
    expect(actual == wanted, message);
}

// Live (not dead) objects of one original type that a player owns, from the published census.
std::size_t held(const gc::GalacticSnapshot& snapshot, const cp::CampaignSetupPlan& plan, gc::PlayerId owner, std::string_view name) {
    gc::TypeId id{};
    for (const auto& binding : plan.type_bindings()) if (binding.original_type == name) id = binding.id;
    if (!id) throw std::runtime_error("no such original type " + std::string(name));
    std::size_t count{};
    for (const auto& object : snapshot.actor_records()) if (!object.dead && object.owner == owner && object.original_type == id) ++count;
    return count;
}
gc::TypeId type_id(const cp::CampaignSetupPlan& plan, std::string_view name) {
    for (const auto& binding : plan.type_bindings()) if (binding.original_type == name) return binding.id;
    throw std::runtime_error("no such original type " + std::string(name));
}
bool listed(const std::vector<gc::TypeId>& ids, gc::TypeId id) { return std::find(ids.begin(), ids.end(), id) != ids.end(); }

void plots_per_faction(const Installed& installed) {
    const auto plan = installed.plan();
    auto plots = must(cp::load_story_plots(*installed.files, installed.data, plan));
    const auto rebel = installed.player_of(plan, "Rebel"), empire = installed.player_of(plan, "Empire"), underworld = installed.player_of(plan, "Underworld");
    expect(plots.plots.size() == 3 && plots.plots[0].owner == rebel && plots.plots[1].owner == empire && plots.plots[2].owner == underworld,
        "WGS-07 the Rebel, Empire and Underworld plots load for their players, in that order");
    expect(plots.subplots.size() == 3 && plots.subplots[0].owner == rebel && plots.subplots[1].owner == empire && plots.subplots[2].owner == underworld,
        "WST-03 each sub-plot belongs to the player its plot was loaded for");
    for (const auto& note : plots.notes) std::cout << "story load note: " << note << '\n';
    expect(plots.notes.empty(), "the stock plots load without a skipped file or dropped event");
    auto engine = must(st::Engine::create({}, std::move(plots.plots), std::move(plots.subplots)));
    expect(engine.diagnostics().empty() && engine.unavailable().empty(), "the sandbox plots use only evaluated events and known rewards");

    // Tech levels set up before the first service reach the plots first; none are set here.
    must(engine.service(eawr::sim::math::Fixed{}, false));
    expect_granted(engine.take_triggered(), (Names{"Rebel_X-Wing_Squadron", "Mon_Mothma_Team", "Droids_Team",
        "E_Ground_Research_Facility", "Grand_Moff_Tarkin_Team", "Emperor_Palpatine_Team"}),
        "start: the X-wing unlock, Mon Mothma and the droids; the Empire's research facility, Tarkin and Palpatine");
    must(engine.service(eawr::sim::math::Fixed::from_raw(eawr::sim::math::Fixed::scale), false));
    expect_granted(engine.take_triggered(), (Names{"UNIVERSAL_STORY_START", "Tyber_Zann_Team", "Bossk_Team", "Urai_Fen_Team", "IG88_Team", "Silri_Team"}),
        "the Underworld plot starts after one second (its intro goal record), then Tyber, Bossk, Urai Fen, IG-88 and Silri");
    st::EconomyNotice tech;
    tech.kind = st::Economy::tech_level; tech.value = 3;
    // Events released by one tech level fire in the sub-plot's walk order (WST-99/100), not in file order.
    must(engine.notify(rebel, tech));
    // Order expectations are regression pins from WST-99, not observed retail vectors.
    expect_granted(engine.take_triggered(), (Names{"Sundered_Heart", "Han_Solo_Team", "Obi_Wan_Team", "Rogue_Squadron_Space",
        "Home_One", "Yoda_Team"}), "Rebel tech 3 releases the Sundered Heart and Han, Obi-Wan and Rogue Squadron, Home One and Yoda");
    must(engine.notify(empire, tech));
    expect_granted(engine.take_triggered(), (Names{"General_Veers_Team", "Boba_Fett_Team", "Accuser_Star_Destroyer"}),
        "Empire tech 3 releases Veers, Boba Fett and the Accuser");
    tech.value = 5;
    must(engine.notify(empire, tech));
    expect_granted(engine.take_triggered(), (Names{"Arc_Hammer", "Admonitor_Star_Destroyer"}), "Empire tech 5 releases the Arc Hammer and the Admonitor");
    must(engine.notify(rebel, tech));
    expect_granted(engine.take_triggered(), (Names{"Luke_Skywalker_Jedi_Team", "Garm_Bel_Iblis_Team"}), "Rebel tech 5 releases Luke and Garm");
    must(engine.notify(underworld, tech));
    expect(engine.take_triggered().empty(), "the Underworld plot has no tech events");
}

// The plots inside the campaign's own GameSession, stepped on 1/2/4/8 workers.
void session(const Installed& installed) {
    std::vector<std::string> baseline;
    std::string baseline_holocron;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        const auto plan = installed.plan();
        const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
        auto root = must(cp::CampaignRoot::create(plan, services));
        const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
        must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
        auto* game = root.game();
        expect(game && game->story_engine() && game->story_engine()->plots().size() == 3, "the live campaign installs its three plots");
        // WGM-134 (#11279): every authored starting ship and squadron stands in its planet's first orbit slot. A company in orbit
        // (a transport fleet) may choose a guard slot (WGM-133).
        const auto& start = game->galaxy().setup();
        std::map<std::pair<gc::PlanetId, gc::PlayerId>, std::size_t> ships;
        for (const auto& fleet : start.fleets) {
            const auto member = std::find_if(start.movement->types.begin(), start.movement->types.end(),
                [&](const auto& row) { return row.type == fleet.members.front().type; });
            if (member != start.movement->types.end() && member->transport) continue;
            ++ships[{fleet.orbit, fleet.owner}];
            if (fleet.orbit_slot != 0) std::cerr << "starting fleet " << fleet.id << " slot " << int(fleet.orbit_slot) << '\n';
            expect(fleet.orbit_slot == 0, "a stock starting ship stands in the first orbit slot");
        }
        expect(std::any_of(ships.begin(), ships.end(), [](const auto& row) { return row.second > 1; }),
            "the stock start has a planet with several starting fleets of one owner");
        eawr::platform::ThreadWorkerAdapter executor(workers);
        std::vector<std::string> trail;
        std::uint64_t underworld_tick{};
        std::size_t refused{};
        std::string holocron; // WST-58: the stock intro goal and its summary request, as published
        std::size_t opens{};
        for (int i = 0; i < 40; ++i) {
            auto tick = must(game->step(executor));
            for (const auto& event : tick.story_presentation) {
                if (const auto* goal = std::get_if<st::GoalChanged>(&event.payload)) holocron += "goal " + goal->tag + " @" + std::to_string(tick.completed_tick) + ";";
                if (const auto* summary = std::get_if<st::SummaryRequest>(&event.payload)) {
                    holocron += "summary " + summary->tag + " chapter " + std::to_string(summary->chapter) + ";";
                    opens += summary->action == st::SummaryAction::open;
                }
            }
            for (const auto& row : tick.story_triggers) {
                trail.push_back(row.event);
                if (row.event == "SPAWN_TYBER") underworld_tick = tick.completed_tick;
                if (row.outcome.rfind("refused", 0) == 0 && (row.reward_type == "SPAWN_HERO" || row.reward_type == "UNIQUE_UNIT" || row.reward_type == "BUILDABLE_UNIT")) {
                    std::cerr << "refused " << row.event << " (" << row.reward_type << "): " << row.outcome << '\n'; ++refused;
                }
            }
            if (i == 0) expect(std::any_of(tick.story_triggers.begin(), tick.story_triggers.end(),
                [](const auto& row) { return row.event == "UNLOCK_X_WINGS"; }), "the Rebel plot's start event fires at the first service");
        }
        expect(underworld_tick > 25 && underworld_tick < 40, "the Underworld plot starts after about thirty frames");
        expect(game->story_engine()->triggered("Story_Sandbox_56_Underworld.XML", "Spawn_Tyber"), "Tyber is granted");
        expect(refused == 0, "no unit or unlock reward of the start events is refused");
        expect(opens == 1 && holocron.find("goal ") == holocron.rfind("goal "),
            "WST-58 the stock intro holocron goal appears once and opens its summary once");
        const auto* intro = game->story_goals(installed.player_of(plan, "Underworld"));
        expect(intro && intro->goals.size() == 1 && !intro->goals.front().remove_after_viewed, "WST-58 the stock intro goal is the tagged one and stays");
        std::cout << "story stock holocron workers=" << workers << ' ' << holocron << std::endl;
        // Part 2 (WST-40/64): the start heroes are in the galaxy and the X-wing unlock locks the Z-95.
        const auto rebel = installed.player_of(plan, "Rebel"), empire = installed.player_of(plan, "Empire"), underworld = installed.player_of(plan, "Underworld");
        auto snapshot = game->galaxy().snapshot();
        for (const auto& [owner, name] : {std::pair{empire, "Grand_Moff_Tarkin_Team"}, std::pair{empire, "Emperor_Palpatine_Team"},
                std::pair{rebel, "Mon_Mothma_Team"}, std::pair{rebel, "Droids_Team"}, std::pair{underworld, "Tyber_Zann_Team"},
                std::pair{underworld, "Bossk_Team"}, std::pair{underworld, "Urai_Fen_Team"}, std::pair{underworld, "IG88_Team"},
                std::pair{underworld, "Silri_Team"}}) {
            const auto count = held(*snapshot, plan, owner, name);
            if (count != 1) std::cerr << name << " held " << count << '\n';
            expect(count == 1, std::string(name) + " is placed once for its owner");
        }
        const auto locks = [&](gc::PlayerId owner) -> const gc::ProductionPlayer& {
            for (const auto& row : snapshot->production()->players) if (row.player == owner) return row;
            throw std::runtime_error("no production player");
        };
        expect(listed(locks(rebel).unlocked, type_id(plan, "Rebel_X-Wing_Squadron")) && listed(locks(rebel).locked, type_id(plan, "Z95_Headhunter_Rebel_Squadron")),
            "WST-64 the X-wing unlock lists the squadron and locks the Z-95");
        // The tech heroes arrive when the owner's level reaches their event (Boba at 1, Veers at 2).
        std::int64_t level{};
        for (const auto& row : snapshot->player_economy()->players) if (row.player == empire) level = row.current_tech;
        for (const auto& [wanted, name] : {std::pair{std::int64_t{1}, "Boba_Fett_Team"}, std::pair{std::int64_t{2}, "General_Veers_Team"}}) {
            if (level < wanted) {
                expect(held(*game->galaxy().snapshot(), plan, empire, name) == 0, std::string(name) + " waits for its tech level");
                must(game->set_technology({empire, wanted, true, true, gc::GalacticSession::TechnologyMaximum::keep}));
                must(game->step(executor));
                level = wanted;
            } else must(game->step(executor));
            expect(held(*game->galaxy().snapshot(), plan, empire, name) == 1, std::string(name) + " is placed when the level is reached");
        }
        // The journal alone reproduces it: a fresh session replays the recording with only the reward replayer bound.
        const auto recording = game->record();
        auto copy = must(cp::GameSession::from_replay(recording));
        must(cp::bind_story_rewards(copy, plan, installed.data));
        while (copy.completed_tick() < recording.final_tick_count) must(copy.step(executor));
        expect(copy.galaxy().state_sha256() == game->galaxy().state_sha256(), "the native journal reconstructs the story heroes, locks and levels");
        const auto digest = game->story_engine()->digest();
        std::cout << "story stock workers=" << workers << " triggers=" << trail.size() << " digest=" << digest << '\n';
        if (workers == 1) { baseline = {digest, game->state_sha256()}; baseline_holocron = holocron; }
        else {
            expect(baseline == (std::vector<std::string>{digest, game->state_sha256()}), "1/2/4/8 workers give equal plot and session digests");
            expect(baseline_holocron == holocron, "1/2/4/8 workers publish the same holocron requests on the same ticks");
        }
    }
}
// WGCH-200/201/203: the live provider resolves planet types from the installed Consortium campaign plan.
void corruption_story_hooks(const Installed& installed) {
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto config = root.game()->record().setup;
    const auto player = installed.player_of(plan, "Underworld");
    const auto seat = std::find_if(config.seats.begin(), config.seats.end(), [&](const auto& row) { return row.player == player; });
    expect(seat != config.seats.end() && config.ability_host && config.ability_host->initial_corruption.size() >= 2,
        "stock Consortium campaign supplies a seat and two initially corrupted planets");
    if (seat == config.seats.end() || !config.ability_host || config.ability_host->initial_corruption.size() < 2) return;
    const auto planet = config.ability_host->initial_corruption[0].planet;
    const auto other = config.ability_host->initial_corruption[1].planet;
    const auto name_of = [&](gc::PlanetId id) {
        for (const auto& location : plan.locations()) if (location.planet && location.planet->id == id) return location.original_type;
        throw std::runtime_error("stock corruption planet has no type name");
    };
    const auto reward = [&](std::string name, std::string type, std::string target, std::vector<std::string> flag = {}) {
        st::EventDef event; event.name = name; event.type = "STORY_CLICK_GUI"; event.params[0] = {name};
        event.reward_type = std::move(type); event.reward_params[0] = {std::move(target)}; event.reward_params[1] = std::move(flag);
        return event;
    };
    // A planet nobody corrupts at start, whose type is authored once, so "the first planet of that type" is unambiguous.
    std::optional<gc::PlanetId> clean;
    const auto& locations = plan.locations();
    for (const auto& location : locations) {
        if (!location.planet) continue;
        const auto id = location.planet->id;
        const auto same_type = std::count_if(locations.begin(), locations.end(),
            [&](const auto& candidate) { return candidate.original_type == location.original_type; });
        const bool corrupted = std::any_of(config.ability_host->initial_corruption.begin(), config.ability_host->initial_corruption.end(),
            [&](const auto& row) { return row.planet == id; });
        // It must author corruption content (a corruptible planet), so a decline cannot come from a planet without any.
        const auto content = std::find_if(config.ability_host->corruption_planets.begin(), config.ability_host->corruption_planets.end(),
            [&](const auto& row) { return row.planet == id; });
        const bool authored = content != config.ability_host->corruption_planets.end()
            && std::any_of(content->slots.begin(), content->slots.end(),
                [](const auto& slot) { return slot.type != gc::corruption_fixture::Type::none; });
        if (same_type == 1 && !corrupted && authored) { clean = id; break; }
    }
    expect(clean.has_value(), "the stock campaign has an uncorrupted planet of a unique type that authors corruption content");
    if (!clean) return;
    st::SubPlotDef plot; plot.name = "CorruptionPolicy.xml"; plot.owner = player; plot.active = true;
    plot.events = {reward("RESTRICT", "RESTRICT_CORRUPTION", name_of(planet)),
        reward("LIFT", "RESTRICT_CORRUPTION", name_of(planet), {"0"}),
        reward("CLOSE_MARKET", "RESTRICT_BLACK_MARKET", name_of(planet)),
        reward("OPEN_MARKET", "RESTRICT_BLACK_MARKET", name_of(planet), {"0"}),
        reward("ENABLE", "ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", name_of(planet)),
        reward("DISABLE", "ENABLE_GALACTIC_CORRUPTION_HOLOGRAM", name_of(planet), {"0"}),
        reward("REMOVE", "REMOVE_CORRUPTION", name_of(planet)),
        reward("SHORT", "REMOVE_CORRUPTION", name_of(other), {"2.5"}),
        reward("MISSING", "RESTRICT_CORRUPTION", "UNKNOWN_PLANET"),
        reward("LOOSE_FLAG", "RESTRICT_CORRUPTION", name_of(planet), {"1.5"}), // read as 1
        reward("BAD_TIME", "REMOVE_CORRUPTION", name_of(planet), {"-1"}),
        reward("REMOVE_AGAIN", "REMOVE_CORRUPTION", name_of(planet)),
        reward("REMOVE_CLEAN", "REMOVE_CORRUPTION", name_of(*clean))};
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = must(cp::GameSession::create(config));
        must(game.install_story({}, {{player, "CorruptionPolicy.xml"}}, {plot}));
        must(cp::bind_story_rewards(game, plan, installed.data));
        std::uint64_t sequence{}; std::vector<std::string> hashes;
        const auto click = [&](const char* name, bool applied) {
            must(game.submit({{game.completed_tick(), seat->seat_id, ++sequence}, gc::GuiClick{name}}));
            const auto tick = must(game.step(executor)); hashes.push_back(tick.state_hash.get());
            expect(tick.story_triggers.size() == 1 && (tick.story_triggers[0].outcome == "applied") == applied,
                std::string("stock corruption story reward outcome: ") + name);
        };
        const auto row = [&](gc::PlanetId id) -> const gc::LiveCorruptionTransition& {
            const auto& rows = game.galaxy().ability_state()->transitions;
            return *std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.planet == id; });
        };
        click("RESTRICT", true); click("ENABLE", true);
        expect(row(planet).restricted && row(planet).hologram_enabled && !row(other).restricted && !row(other).hologram_enabled,
            "stock story flags affect only the first named planet");
        click("CLOSE_MARKET", true);
        expect(row(planet).black_market_restricted && !row(other).black_market_restricted, "RESTRICT_BLACK_MARKET closes only the named planet's market");
        click("OPEN_MARKET", true);
        expect(!row(planet).black_market_restricted && row(planet).restricted, "zero opens the market and leaves the corruption restriction");
        const auto identities = eawr::checkpoint::game_identities(config);
        // A restored game reinstalls the plots and the live reward provider, like the session that saved it.
        eawr::checkpoint::GameLoadOptions load;
        load.configure_session = [&](cp::GameSession& fresh) -> eawr::core::Result<void> {
            if (auto story = fresh.install_story({}, {{player, "CorruptionPolicy.xml"}}, {plot}); !story) return story;
            return cp::bind_story_rewards(fresh, plan, installed.data);
        };
        const auto saved = must(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto restored = must(eawr::checkpoint::load_game_checkpoint(saved, identities, load, executor));
        expect(restored.session.galaxy().ability_state()->transitions == game.galaxy().ability_state()->transitions,
            "stock checkpoint reconstructs restriction and hologram flags");
        click("MISSING", false); click("LOOSE_FLAG", true); click("BAD_TIME", false);
        click("REMOVE", true);
        expect(row(planet).transition.decreasing && row(planet).transition.end - row(planet).transition.start == 300,
            "actor-free REMOVE_CORRUPTION defaults to ten seconds despite actor restriction");
        // A second removal while one runs is declined and changes neither the transition nor the journal.
        const auto running = row(planet).transition;
        const auto journaled = game.galaxy().record().native_effects.size();
        click("REMOVE_AGAIN", false);
        expect(row(planet).transition.start == running.start && row(planet).transition.end == running.end
            && row(planet).transition.decreasing && game.galaxy().record().native_effects.size() == journaled,
            "a second REMOVE_CORRUPTION while one runs is declined without a journal entry");
        // Removal on a planet that is not corrupted is declined and leaves it untouched.
        // Preconditions: the planet has a live row and no corruption, so the decline is the "nothing to remove" rule and not a missing row.
        const auto& clean_rows = game.galaxy().ability_state()->transitions;
        const auto clean_row = std::find_if(clean_rows.begin(), clean_rows.end(), [&](const auto& value) { return value.planet == *clean; });
        const auto& economy_rows = game.galaxy().snapshot()->economy_corruption()->planets;
        const auto clean_economy = std::find_if(economy_rows.begin(), economy_rows.end(), [&](const auto& value) { return value.planet == *clean; });
        expect(clean_row != clean_rows.end() && clean_economy != economy_rows.end()
            && clean_economy->corruption == gc::corruption_fixture::Type::none && !clean_row->transition.active(),
            "the REMOVE_CLEAN planet has live corruption rows and no corruption before the click");
        if (clean_row == clean_rows.end() || clean_economy == economy_rows.end()) return;
        const auto clean_journaled = game.galaxy().record().native_effects.size();
        click("REMOVE_CLEAN", false);
        expect(!row(*clean).transition.active() && game.galaxy().record().native_effects.size() == clean_journaled,
            "REMOVE_CORRUPTION on an uncorrupted planet is declined without a journal entry");
        // Save in the middle of the removal: the loaded copy finishes it in step with the original.
        const auto middle = must(eawr::checkpoint::save_game_checkpoint(game, identities));
        auto midway = must(eawr::checkpoint::load_game_checkpoint(middle, identities, load, executor));
        expect(midway.session.galaxy().ability_state()->transitions == game.galaxy().ability_state()->transitions,
            "a checkpoint taken mid-removal restores the running transition");
        for (unsigned guard = 0; row(planet).transition.active(); ++guard) {
            expect(guard < 600, "the story removal completes within a bounded number of ticks");
            if (guard >= 600) break;
            const auto hash = must(game.step(executor)).state_hash.get();
            hashes.push_back(hash);
            expect(must(midway.session.step(executor)).state_hash.get() == hash, "the mid-removal checkpoint continues equal to the uninterrupted game");
        }
        expect(!row(planet).transition.active() && row(planet).transition.current == gc::corruption_fixture::Type::none
            && midway.session.galaxy().ability_state()->transitions == game.galaxy().ability_state()->transitions,
            "the removal completes to no corruption in both the original and the restored game");
        click("SHORT", true);
        expect(row(other).transition.decreasing && row(other).transition.end - row(other).transition.start == 75,
            "REMOVE_CORRUPTION honors the authored fractional duration");
        click("LIFT", true); click("DISABLE", true);
        expect(!row(planet).restricted && !row(planet).hologram_enabled, "zero clears both story flags");
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "stock corruption story hooks are equal on 1/2/4/8 workers");
    }
}

// WST-43 INVADE_PLANET on the installed Consortium sandbox: an Underworld fleet launches a landed company and the console
// moves it over an emptied hostile planet (chosen by rule, so no name is special); a plot of click-triggered rewards invades it. The first
// invasion is taken over by an armed STORY_LAND_ON mission for the planet (WST-118: the transport stays in orbit, the mission
// event fires in the same step); once that event has fired, the second joins the invasion queue and the next step, which finds
// no fight, lands the transport. Refusals (the owner's own planet, a company no transport in orbit represents, a planet the
// galaxy lacks) write nothing. Both orders are journaled (kind 20, operation 7); a replay with the plot installed reproduces
// the state and the plot digest, and a corrupt operation 7 entry is refused. Equal on 1/2/4/8 workers. The order is the local
// player's even when the plot belongs to an ally, and lands nothing in a session without a land battle owner.
void story_invasion(const Installed& installed) {
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    auto config = root.game()->record().setup;
    const auto player = installed.player_of(plan, "Underworld");
    const auto seat = std::find_if(config.seats.begin(), config.seats.end(), [&](const auto& row) { return row.player == player && row.active; });
    expect(seat != config.seats.end() && config.census && config.control, "the sandbox setup has an Underworld seat, a census and political control");
    if (seat == config.seats.end() || !config.census || !config.control) return;
    std::map<gc::PlanetId, std::string> planet_names;
    std::map<std::string, gc::PlanetId> first_of;
    for (const auto& location : plan.locations()) if (location.planet) {
        planet_names.emplace(location.planet->id, location.original_type);
        const auto at = first_of.emplace(location.original_type, location.planet->id).first;
        at->second = std::min(at->second, location.planet->id);
    }
    std::map<gc::TypeId, std::string> type_names;
    for (const auto& binding : plan.type_bindings()) type_names.emplace(binding.id, binding.original_type);
    const auto allied = [&](gc::PlayerId other) {
        if (other == player) return true;
        return std::any_of(config.control->relations.begin(), config.control->relations.end(),
            [&](const auto& row) { return row.player == player && row.other == other && row.allied; });
    };
    // The invading fleet: an Underworld fleet in orbit of an Underworld planet, which first launches one of the planet's landed
    // companies. The target: a planet a player the Underworld is not allied with holds, with nobody else's fleet in orbit; the
    // console hands it to another such player, which takes its old owner's forces away, and moves the fleet there. These are
    // recorded orders (the setup admits the console's), so the replay below plays them too.
    auto setup = config;
    setup.debug_commands = true;
    std::vector<gc::PlayerId> hostiles;
    for (const auto& row : config.players) if (!allied(row.player_id)) hostiles.push_back(row.player_id);
    std::optional<gc::PlanetId> target;
    gc::PlayerId new_owner{};
    for (const auto& planet : config.planets) {
        const auto name = planet_names.find(planet.id);
        if (name == planet_names.end() || first_of.at(name->second) != planet.id || allied(planet.owner) || !planet.owner) continue;
        if (std::any_of(config.fleets.begin(), config.fleets.end(), [&](const auto& fleet) { return fleet.orbit == planet.id && fleet.owner != planet.owner; }))
            continue;
        const auto surface = std::find_if(config.control->planets.begin(), config.control->planets.end(), [&](const auto& row) { return row.planet == planet.id; });
        if (surface == config.control->planets.end() || !surface->surface_accessible) continue;
        const auto other = std::find_if(hostiles.begin(), hostiles.end(), [&](gc::PlayerId id) { return id != planet.owner; });
        if (other == hostiles.end()) continue;
        target = planet.id; new_owner = *other; break;
    }
    expect(target.has_value(), "the sandbox has a planet two players the Underworld is not allied with could hold");
    if (!target) return;
    struct Staging { gc::FleetId fleet{}; eawr::sim::EntityId company{}; };
    const auto stage = [&](cp::GameSession& game, const Staging& with, std::uint64_t& sequence, const eawr::sim::PartitionExecutor& executor) {
        for (gc::CommandPayload payload : {gc::CommandPayload{gc::LaunchFromSurface{{with.company}, with.fleet, 0}},
                 gc::CommandPayload{gc::DebugSetPlanetOwner{*target, new_owner}}, gc::CommandPayload{gc::DebugSetFleetOrbit{with.fleet, *target}}}) {
            must(game.submit({{game.completed_tick(), seat->seat_id, ++sequence}, std::move(payload)}));
            must(game.step(executor));
        }
    };
    std::optional<Staging> staging;
    eawr::sim::EntityId transport{};
    for (const auto& fleet : config.fleets) {
        if (fleet.owner != player || fleet.motion.transit || staging) continue;
        const auto surface = std::find_if(config.control->planets.begin(), config.control->planets.end(), [&](const auto& row) { return row.planet == fleet.orbit; });
        if (surface == config.control->planets.end()) continue;
        for (const auto& force : surface->landed) {
            if (force.owner != player) continue;
            const auto* type = plan.original_type(force.type);
            if (!type || type->named_hero.value_or(false)) continue; // a hero company's landing is a STORY_DEPLOY, not asked here
            auto probe = must(cp::GameSession::create(setup));
            eawr::platform::ThreadWorkerAdapter executor(1);
            std::uint64_t sequence{};
            stage(probe, {fleet.id, force.id}, sequence, executor);
            const auto chosen = probe.galaxy().story_invasion_transport(player, *target, 0);
            if (!chosen) continue;
            staging = Staging{fleet.id, force.id}; transport = *chosen; break;
        }
    }
    expect(staging.has_value(), "an Underworld fleet launches a landed company whose transport can invade the target");
    if (!staging) return;
    // The staged world, for the names the plot uses.
    auto staged = must(cp::GameSession::create(setup));
    {
        eawr::platform::ThreadWorkerAdapter executor(1);
        std::uint64_t sequence{};
        stage(staged, *staging, sequence, executor);
    }
    const auto staged_world = staged.galaxy().snapshot();
    const auto staged_records = staged_world->actor_records();
    const auto staged_planets = staged_world->planets();
    // An Underworld planet, for the refusal at an allied planet.
    const auto own = std::find_if(staged_planets.begin(), staged_planets.end(), [&](const auto& planet) {
        const auto name = planet_names.find(planet.id);
        return planet.owner == player && name != planet_names.end() && first_of.at(name->second) == planet.id;
    });
    expect(own != staged_planets.end(), "the Underworld holds a planet");
    if (own == staged_planets.end()) return;
    const auto own_name = planet_names.at(own->id);
    const auto represented = std::find_if(staged_records.begin(), staged_records.end(), [&](const auto& object) { return object.id == transport; })->original_type;
    const auto company = type_names.at(represented);
    // A registered type nothing at the target is.
    std::set<gc::TypeId> present;
    for (const auto& object : staged_records) if (object.planet == *target) present.insert(object.original_type);
    std::string absent;
    for (const auto& [id, name] : type_names) if (!present.contains(id) && plan.original_type(id)) { absent = name; break; }
    const auto& planet = planet_names.at(*target);
    std::string faction;
    for (const auto& binding : plan.player_bindings()) if (binding.player.player_id == player) faction = binding.faction;
    const auto click_event = [](std::string name, std::string reward, std::vector<std::string> params) {
        st::EventDef event; event.name = name; event.type = "STORY_CLICK_GUI"; event.params[0] = {name};
        event.reward_type = std::move(reward);
        for (std::size_t i = 0; i < params.size(); ++i) if (!params[i].empty()) event.reward_params[i] = {params[i]};
        return event;
    };
    st::EventDef mission; mission.name = "MISSION_AT_TARGET"; mission.type = "STORY_LAND_ON"; mission.params[0] = {planet};
    mission.reward_type = "LINK_TACTICAL";
    mission.reward_params[0] = {planet}; mission.reward_params[1] = {"LAND"}; mission.reward_params[2] = {faction};
    mission.reward_params[3] = {"Story_Map.ted"}; mission.reward_params[4] = {"Empire"};
    // The original queues the invasion, so its landing is told after INVADE has woken the events that wait on it (WST-43).
    st::EventDef woken; woken.name = "WOKEN_BY_INVADE"; woken.type = "STORY_LAND_ON"; woken.params[0] = {planet}; woken.prereqs = {{"INVADE"}};
    st::SubPlotDef plot; plot.name = "InvasionPolicy.xml"; plot.owner = player; plot.active = true;
    plot.events = {click_event("INVADE_OWN", "INVADE_PLANET", {own_name, company}),
        click_event("INVADE_NOBODY", "INVADE_PLANET", {planet, absent}),
        click_event("INVADE_MISSING", "INVADE_PLANET", {"Not_A_Planet_In_This_Galaxy", company}),
        click_event("INVADE", "INVADE_PLANET", {planet, company}),
        click_event("INVADE_ANY", "INVADE_PLANET", {planet, ""}), mission, woken};
    const auto install_plot = [&](cp::GameSession& game, const st::SubPlotDef& policy, bool land_owner) -> eawr::core::Result<void> {
        // The target holds nothing that fights, so the land battle owner admits no battle.
        if (land_owner) game.set_native_conflict_service([](const auto&, const auto&, auto) {
            return eawr::core::Result<std::optional<cp::RecordedAdmission>>::success(std::nullopt);
        });
        if (auto story = game.install_story({}, {{policy.owner, policy.name}}, {policy}); !story) return story;
        cp::bind_story_identities(game, plan);
        return cp::bind_story_rewards(game, plan, installed.data);
    };
    const auto install = [&](cp::GameSession& game) { return install_plot(game, plot, true); };
    const auto order_entry = [&](gc::PlayerId by, bool taken_over = false) {
        std::vector<std::uint8_t> bytes{7};
        for (const auto& [value, size] : {std::pair<std::uint64_t, unsigned>{by, 4}, {*target, 8}, {transport, 8}})
            for (unsigned i = 0; i < size; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        if (taken_over) bytes.push_back(1);
        return bytes;
    };
    const auto invasions = [](const cp::GameSession& game) {
        std::vector<std::vector<std::uint8_t>> rows;
        for (const auto& effect : game.galaxy().record().native_effects)
            if (effect.kind == gc::NativeEffectKind::story_reward && !effect.payload.empty() && effect.payload.front() == 7) rows.push_back(effect.payload);
        return rows;
    };
    const auto in_orbit = [&](const cp::GameSession& game) {
        for (const auto& fleet : game.galaxy().snapshot()->fleets())
            if (fleet.orbit == *target && std::any_of(fleet.members.begin(), fleet.members.end(), [&](const auto& m) { return m.id == transport; })) return true;
        return false;
    };
    const auto landed = [&](const cp::GameSession& game) {
        const auto* control = game.galaxy().snapshot()->control();
        if (!control) return false;
        for (const auto& row : control->planets)
            if (row.planet == *target) return std::any_of(row.landed.begin(), row.landed.end(), [&](const auto& force) { return force.id == transport; });
        return false;
    };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = must(cp::GameSession::create(setup));
        must(install(game));
        std::uint64_t sequence{}; std::vector<std::string> hashes;
        stage(game, *staging, sequence, executor);
        std::vector<gc::story::Triggered> rows;
        const auto click = [&](const char* name) {
            must(game.submit({{game.completed_tick(), seat->seat_id, ++sequence}, gc::GuiClick{name}}));
            const auto tick = must(game.step(executor)); hashes.push_back(tick.state_hash.get());
            rows = tick.story_triggers;
            const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& value) { return value.event == name; });
            return row == rows.end() ? std::string("not triggered") : row->outcome;
        };
        for (const auto* name : {"INVADE_OWN", "INVADE_NOBODY", "INVADE_MISSING"}) {
            const auto outcome = click(name);
            expect(outcome.rfind("refused: ", 0) == 0 && invasions(game).empty() && in_orbit(game),
                std::string("WST-43 a refused INVADE_PLANET writes no journal entry and moves nothing: ") + name + " (" + outcome + ")");
        }
        const auto taken = click("INVADE");
        expect(taken == "applied" && in_orbit(game) && !landed(game) && !game.galaxy().pending_native_invasion(),
            "WST-43/118 the invasion is taken over by the planet's armed mission: the transport stays in orbit (" + taken + ")");
        expect(std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.event == "MISSION_AT_TARGET"; }),
            "WST-43/118 the mission event hears the landing in the same step");
        expect(game.story_engine()->triggered(plot.name, "WOKEN_BY_INVADE"), "WST-43 an event that the invasion's own event wakes hears its landing");
        const auto first = invasions(game);
        expect(first.size() == 1 && first.front() == order_entry(player, true),
            "WST-43 the invasion journals operation 7 with the player, the planet, the transport and that a plot took it over");
        const auto plain = click("INVADE_ANY");
        const auto* queued = game.galaxy().pending_native_invasion();
        expect(plain == "applied" && in_orbit(game) && !landed(game) && invasions(game).size() == 2 && queued
            && queued->invader == player && queued->planet == *target && queued->transports.size() == 1 && queued->transports.front().id == transport,
            "WST-43 with the mission spent, any company's invasion queues that one transport (" + plain + ")");
        hashes.push_back(must(game.step(executor)).state_hash.get());
        expect(landed(game) && !in_orbit(game) && !game.galaxy().pending_native_invasion(),
            "WST-43 the next step finds no fight and lands the transport");
        must(game.step(executor));
        // The journal and the plot reproduce it: a replay of the recording with the same plot and reward provider.
        const auto recording = game.record();
        const auto bytes = must(gc::write_replay(recording));
        expect(must(gc::parse_replay(bytes)) == recording, "WST-43 the recording with operation 7 entries survives its bytes");
        auto copy = must(cp::GameSession::from_replay(must(gc::parse_replay(bytes))));
        must(install(copy));
        while (copy.completed_tick() < recording.final_tick_count) must(copy.step(executor));
        expect(copy.galaxy().state_sha256() == game.galaxy().state_sha256() && landed(copy)
            && copy.story_engine()->digest() == game.story_engine()->digest(),
            "WST-43 a replay lands the same transport and fires the same mission event");
        // A recording from before the answer and operation 20: its plots are asked when the replay queues the invasion.
        auto older = recording;
        older.native_authors.clear(); // nor does it name the writers of its entries (#13296)
        std::erase_if(older.native_effects, [](const auto& effect) {
            return effect.kind == gc::NativeEffectKind::story_reward && !effect.payload.empty() && effect.payload.front() == 20; });
        std::uint64_t number{};
        std::size_t answers{};
        for (auto& effect : older.native_effects) {
            effect.sequence = ++number;
            if (effect.kind != gc::NativeEffectKind::story_reward || effect.payload.size() != order_entry(player, true).size() || effect.payload.front() != 7) continue;
            effect.payload.pop_back(); ++answers;
        }
        expect(answers == 1 && older.native_effects.size() + 2 == recording.native_effects.size(), "WST-43 one answer and two reward marks make the difference");
        auto old_copy = must(cp::GameSession::from_replay(older));
        must(install(old_copy));
        while (old_copy.completed_tick() < older.final_tick_count) must(old_copy.step(executor));
        expect(landed(old_copy) && !in_orbit(old_copy) && !old_copy.galaxy().pending_native_invasion()
            && old_copy.story_engine()->digest() == game.story_engine()->digest(), "WST-43 an older recording without the answer still replays to the same landing");
        auto corrupt = recording;
        for (auto& effect : corrupt.native_effects)
            if (effect.kind == gc::NativeEffectKind::story_reward && !effect.payload.empty() && effect.payload.front() == 7) { effect.payload.push_back(0); break; }
        bool refused = false;
        if (auto bad = cp::GameSession::from_replay(corrupt); !bad) refused = true;
        else if (install(bad.value())) {
            while (!refused && bad.value().completed_tick() < corrupt.final_tick_count) refused = !bad.value().step(executor);
        } else refused = true;
        expect(refused, "WST-43 an operation 7 entry with a trailing byte is refused on replay");
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "WST-43 the invasions are equal on 1/2/4/8 workers");
    }
    // An earlier reward of the same step decides about the landing: its notice fires the event that orders the invasion, and that event
    // arms the mission that takes it over. A replay repeats the step's world effects before its story has armed the mission, so the
    // recorded answer has to decide. In the last row nothing takes the landing over and a later reward of the step hands the planet to
    // the invader: the replay admits the invasion before that, as the live game did. Each recording ends on the step itself.
    std::string ship; // a unit of the player that forms a fleet of its own
    for (const auto& fleet : staged_world->fleets()) for (const auto& member : fleet.members) {
        if (fleet.owner != player || !ship.empty()) continue;
        const auto object = std::find_if(staged_records.begin(), staged_records.end(), [&](const auto& row) { return row.id == member.id; });
        const auto trait = std::find_if(setup.fleet_control->types.begin(), setup.fleet_control->types.end(), [&](const auto& row) { return row.type == member.type; });
        if (object == staged_records.end() || trait == setup.fleet_control->types.end() || trait->transport) continue;
        const auto* type = plan.original_type(object->original_type);
        if (type && !type->named_hero.value_or(false)) ship = type_names.at(object->original_type);
    }
    expect(!ship.empty(), "the Underworld has a ship to give");
    auto by_tech = click_event("INVADE", "INVADE_PLANET", {planet, company}); by_tech.type = "STORY_TECH_LEVEL";
    by_tech.params[0] = {"0"}; by_tech.prereqs = {{"ARM"}};
    auto by_link = by_tech; by_link.type = "STORY_ENTER"; by_link.params[0].clear();
    auto by_unit = by_tech; by_unit.type = "STORY_CONSTRUCT"; by_unit.params[0] = {ship}; // told beside the unit's orbit link (WST-33)
    auto gated = mission; gated.prereqs = {{"INVADE"}};
    struct Row { const char* what; std::vector<st::EventDef> events; bool taken; };
    auto direct = click_event("INVADE", "INVADE_PLANET", {planet, company}); direct.params[0] = {"GO"};
    auto give = click_event("GIVE", "PLANET_FACTION", {planet, faction}); // given right after INVADE's own reward
    give.type = "STORY_TRIGGER"; give.params[0].clear(); give.prereqs = {{"INVADE"}};
    const std::vector<Row> rows_of_step{
        {"technology", {click_event("GO", "SET_TECH_LEVEL", {faction, "0"}), by_tech, gated, woken}, true},
        {"orbit link", {click_event("GO", "UNIQUE_UNIT", {ship, own_name, "1"}), by_link, gated, woken}, true},
        {"construction", {click_event("GO", "UNIQUE_UNIT", {ship, own_name, "1"}), by_unit, gated, woken}, true},
        {"later reward", {direct, give, woken}, false},
    };
    for (const auto& row : rows_of_step) {
        const std::string what = std::string("WST-43 ") + row.what + ": ";
        auto nested = plot; nested.name = "InvasionInAReward.xml";
        nested.events = row.events; nested.events.push_back(click_event("ARM", "", {}));
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto live = must(cp::GameSession::create(setup));
            must(install_plot(live, nested, true));
            std::uint64_t sequence{};
            stage(live, *staging, sequence, executor);
            std::string outcomes;
            for (const auto* key : {"ARM", "GO"}) {
                must(live.submit({{live.completed_tick(), seat->seat_id, ++sequence}, gc::GuiClick{key}}));
                for (const auto& fired : must(live.step(executor)).story_triggers) outcomes += fired.event + "=" + fired.outcome + ";";
            }
            const auto orders = invasions(live);
            expect(orders.size() == 1 && orders.front() == order_entry(player, row.taken), what + "one invasion is journaled with the plots' answer (" + outcomes + ")");
            expect(live.story_engine()->triggered(nested.name, "WOKEN_BY_INVADE"), what + "the event the invasion wakes hears its landing");
            if (row.taken) expect(live.story_engine()->triggered(nested.name, mission.name) && !live.galaxy().pending_native_invasion(),
                what + "the mission armed in the same step takes the landing (" + outcomes + ")");
            const auto recording = live.record();
            auto copy = must(cp::GameSession::from_replay(recording));
            must(install_plot(copy, nested, true));
            while (copy.completed_tick() < recording.final_tick_count) must(copy.step(executor));
            expect(bool(copy.galaxy().pending_native_invasion()) == bool(live.galaxy().pending_native_invasion()), what + "a replay admits the same invasion or none");
            expect(copy.story_engine()->digest() == live.story_engine()->digest() && copy.galaxy().state_sha256() == live.galaxy().state_sha256()
                && copy.galaxy().native_effects().size() == live.galaxy().native_effects().size(), what + "a replay ends in the live state");
            if (row.taken) { must(live.step(executor)); must(copy.step(executor)); }
            expect(copy.galaxy().state_sha256() == live.galaxy().state_sha256() && copy.story_engine()->digest() == live.story_engine()->digest(),
                what + "and goes on like the live game");
            if (workers == 1U) reference = live.galaxy().state_sha256();
            expect(live.galaxy().state_sha256() == reference, what + "equal on 1/2/4/8 workers");
        }
    }
    // WST-57: a story script's own Invade (operation 8). What arms or suspends the mission in the same frame, here a plan script's plot
    // edit, is in no journal, so the plots of a replay would answer differently: the recorded answer decides.
    for (const bool armed : {true, false}) {
        const std::string what = armed ? "WST-57 a mission armed by a script: " : "WST-57 a mission suspended by a script: ";
        auto scripted = plot; scripted.name = "ScriptedInvasion.xml"; scripted.active = !armed; scripted.events = {mission};
        std::string reference;
        for (const auto workers : {1U, 2U, 4U, 8U}) {
            eawr::platform::ThreadWorkerAdapter executor(workers);
            auto live = must(cp::GameSession::create(setup));
            must(install_plot(live, scripted, true));
            gc::GalacticSession* world{};
            must(live.configure_native_replay_owners([&](gc::GalacticSession& owner) { world = &owner; return eawr::core::Result<void>::success(); }));
            std::uint64_t sequence{};
            stage(live, *staging, sequence, executor);
            st::PlotCommand edit; edit.op = armed ? st::PlotCommand::Op::activate : st::PlotCommand::Op::suspend; edit.subplot = scripted.name;
            must(live.apply_story_plot(edit));
            const std::vector<eawr::sim::EntityId> landing{transport};
            const bool queued = must(cp::land_scripted_invasion(*world, player, *target, landing));
            expect(queued != armed && bool(live.galaxy().pending_native_invasion()) != armed && in_orbit(live),
                what + "the live plots decide about the landing");
            const auto recording = live.record();
            auto copy = must(cp::GameSession::from_replay(must(gc::parse_replay(must(gc::write_replay(recording))))));
            must(install_plot(copy, scripted, true));
            while (copy.completed_tick() < recording.final_tick_count) must(copy.step(executor));
            expect(bool(copy.galaxy().pending_native_invasion()) != armed && copy.galaxy().state_sha256() == live.galaxy().state_sha256(),
                what + "a replay admits the same invasion or none");
            if (workers == 1U) reference = live.galaxy().state_sha256();
            expect(live.galaxy().state_sha256() == reference, what + "equal on 1/2/4/8 workers");
        }
    }
    // A plot of another player, allied with the Underworld here, invades with the Underworld's transport.
    const auto friends = [&](gc::PlayerId a, gc::PlayerId b) {
        return std::any_of(config.control->relations.begin(), config.control->relations.end(),
            [&](const auto& row) { return row.player == a && row.other == b && row.allied; });
    };
    const auto ally = std::find_if(hostiles.begin(), hostiles.end(), [&](gc::PlayerId id) { return id != new_owner && !friends(id, new_owner); });
    expect(ally != hostiles.end(), "the sandbox has a third player to ally with the Underworld");
    if (ally == hostiles.end()) return;
    auto alliance = setup;
    for (auto& row : alliance.control->relations)
        if ((row.player == player && row.other == *ally) || (row.player == *ally && row.other == player)) row.allied = true;
    st::EventDef timed; timed.name = "ALLY_INVADES"; timed.type = "STORY_ELAPSED"; timed.params[0] = {"1"};
    timed.reward_type = "INVADE_PLANET"; timed.reward_params[0] = {planet};
    st::SubPlotDef policy; policy.name = "AllyPolicy.xml"; policy.owner = *ally; policy.active = true; policy.events = {timed};
    for (const bool land_owner : {true, false}) {
        const std::string label = land_owner ? " (land battle owner)" : " (no land battle owner)";
        eawr::platform::ThreadWorkerAdapter executor(1);
        auto game = must(cp::GameSession::create(alliance));
        must(install_plot(game, policy, land_owner));
        std::uint64_t sequence{};
        stage(game, *staging, sequence, executor);
        std::string outcome;
        for (int i = 0; i < 120 && outcome.empty(); ++i)
            for (const auto& row : must(game.step(executor)).story_triggers) if (row.event == "ALLY_INVADES") outcome = row.outcome;
        const auto written = invasions(game);
        expect(written.size() == 1 && written.front() == order_entry(land_owner ? player : 0),
            "WST-43 the order is the local player's, not the plot owner's" + label + ": " + outcome);
        expect((outcome == "applied") == land_owner, "WST-43 the reward names an order nobody can fight" + label + ": " + outcome);
        must(game.step(executor));
        expect(landed(game) == land_owner && in_orbit(game) != land_owner, "WST-43 only a session with a land battle owner lands it" + label);
    }
}

// WST-43 MOVE_FLEET on the installed Consortium sandbox. The friendly filter merges the local player's fleets in orbit of the source
// into the first and orders it to the destination; the enemy filter orders a fleet that is not the local player's ally's, under its
// own owner. A missing planet, an unknown filter and a filter that takes nothing move nothing. A replay reproduces the state from the
// ordinary fleet journal entries, equal on 1/2/4/8 workers.
void story_fleet_move(const Installed& installed) {
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto config = root.game()->record().setup;
    const auto local = plan.solo_reference_human();
    expect(local.has_value() && config.control, "the sandbox has a local player and political control");
    if (!local || !config.control) return;
    const auto seat = std::find_if(config.seats.begin(), config.seats.end(), [&](const auto& row) { return row.player == *local && row.active; });
    expect(seat != config.seats.end(), "the local player has a seat");
    if (seat == config.seats.end()) return;
    std::map<gc::PlanetId, std::string> planet_names;
    std::map<std::string, gc::PlanetId> first_of;
    for (const auto& location : plan.locations()) if (location.planet) {
        planet_names.emplace(location.planet->id, location.original_type);
        const auto at = first_of.emplace(location.original_type, location.planet->id).first;
        at->second = std::min(at->second, location.planet->id);
    }
    const auto named = [&](gc::PlanetId id) {
        const auto at = planet_names.find(id);
        return at != planet_names.end() && first_of.at(at->second) == id;
    };
    const auto allied = [&](gc::PlayerId other) {
        return other == *local || std::any_of(config.control->relations.begin(), config.control->relations.end(),
            [&](const auto& row) { return row.player == *local && row.other == other && row.allied; });
    };
    const auto neighbour = [&](gc::PlanetId from) -> gc::PlanetId {
        for (const auto& route : config.routes) {
            const auto other = route.from == from ? route.to : route.to == from ? route.from : gc::PlanetId{};
            if (other && named(other)) return other;
        }
        return {};
    };
    // The path of the enemy filter is found for the local player's first enemy, so the ordered fleet is one of theirs.
    gc::PlayerId enemy{};
    {
        const auto snapshot = root.game()->galaxy().snapshot();
        for (const auto& row : config.players) {
            const auto stance = cp::read_player_stance(*snapshot, *local, row.player_id);
            if (!enemy && stance && stance->enemy) enemy = row.player_id;
        }
    }
    gc::PlanetId source{}, away{}, enemy_source{}, enemy_away{};
    for (const auto& fleet : config.fleets) {
        if (fleet.motion.transit || !named(fleet.orbit) || !neighbour(fleet.orbit)) continue;
        if (fleet.owner == *local && !source) { source = fleet.orbit; away = neighbour(source); }
        if (fleet.owner == enemy && !enemy_source) { enemy_source = fleet.orbit; enemy_away = neighbour(enemy_source); }
    }
    expect(source && enemy_source && source != enemy_source, "the sandbox has a fleet of the local player and one of its first enemy");
    if (!source || !enemy_source) return;
    const auto orbit_fleets = [](const gc::GalacticSnapshot& snapshot, gc::PlanetId at) {
        std::vector<gc::Fleet> out;
        for (const auto& fleet : snapshot.fleets()) if (fleet.orbit == at && !fleet.motion.transit) out.push_back(fleet);
        return out;
    };
    const auto click_event = [](std::string name, std::vector<std::string> params) {
        st::EventDef event; event.name = name; event.type = "STORY_CLICK_GUI"; event.params[0] = {name};
        event.reward_type = "MOVE_FLEET";
        for (std::size_t i = 0; i < params.size(); ++i) event.reward_params[i] = {params[i]};
        return event;
    };
    st::SubPlotDef plot; plot.name = "MovePolicy.xml"; plot.owner = *local; plot.active = true;
    const auto& from = planet_names.at(source);
    const auto& to = planet_names.at(away);
    plot.events = {click_event("MOVE_MISSING", {"Not_A_Planet_In_This_Galaxy", to, "FILTER_FRIENDLY_ONLY"}),
        click_event("MOVE_FILTER", {from, to, "FILTER_NOTHING"}),
        click_event("MOVE_NONE", {from, to, "FILTER_ENEMY_ONLY"}),
        click_event("MOVE_OWN", {from, to, "FILTER_FRIENDLY_ONLY"}),
        click_event("MOVE_ENEMY", {planet_names.at(enemy_source), planet_names.at(enemy_away), "FILTER_ENEMY_ONLY"})};
    const auto install = [&](cp::GameSession& game) -> eawr::core::Result<void> {
        if (auto story = game.install_story({}, {{plot.owner, plot.name}}, {plot}); !story) return story;
        cp::bind_story_identities(game, plan);
        return cp::bind_story_rewards(game, plan, installed.data);
    };
    std::vector<std::string> baseline;
    for (const auto workers : {1U, 2U, 4U, 8U}) {
        eawr::platform::ThreadWorkerAdapter executor(workers);
        auto game = must(cp::GameSession::create(config));
        must(install(game));
        std::uint64_t sequence{}; std::vector<std::string> hashes;
        const auto click = [&](const char* name) {
            must(game.submit({{game.completed_tick(), seat->seat_id, ++sequence}, gc::GuiClick{name}}));
            const auto tick = must(game.step(executor)); hashes.push_back(tick.state_hash.get());
            std::string outcome;
            for (const auto& row : tick.story_triggers)
                if (row.event == name) outcome += (outcome.empty() ? "" : " | ") + row.outcome;
            return outcome.empty() ? std::string("not triggered") : outcome;
        };
        const auto own_before = orbit_fleets(*game.galaxy().snapshot(), source);
        const auto other_before = orbit_fleets(*game.galaxy().snapshot(), enemy_source);
        for (const auto* name : {"MOVE_MISSING", "MOVE_FILTER", "MOVE_NONE"}) {
            const auto outcome = click(name);
            expect(outcome.rfind("refused: ", 0) == 0 && orbit_fleets(*game.galaxy().snapshot(), source).size() == own_before.size(),
                std::string("WST-43 a refused MOVE_FLEET moves nothing: ") + name + " (" + outcome + ")");
        }
        // The first taken fleet is under way from the source to the destination and the same owner's other taken fleets are gone
        // into it. Members that cannot travel stay behind as with a player's order, so their number is not compared.
        const auto moved = [&](const std::vector<gc::Fleet>& before, gc::PlanetId at, gc::PlanetId destination, bool own, std::string& seen) {
            std::vector<gc::Fleet> taken;
            for (const auto& fleet : before) if (allied(fleet.owner) == own) taken.push_back(fleet);
            std::stable_sort(taken.begin(), taken.end(), [](const auto& a, const auto& b) { return a.motion.orbit_entry < b.motion.orbit_entry; });
            if (taken.empty()) return false;
            const auto snapshot = game.galaxy().snapshot();
            bool sent = false, merged = true;
            seen = "owner " + std::to_string(taken.front().owner) + ", " + std::to_string(taken.size()) + " fleets taken";
            for (const auto& fleet : snapshot->fleets()) {
                if (fleet.id == taken.front().id) {
                    seen += fleet.motion.transit ? ", first in transit" : ", first still in orbit";
                    sent = fleet.owner == taken.front().owner && fleet.motion.transit
                        && fleet.motion.transit->path.front() == at && fleet.motion.transit->path.back() == destination;
                } else if (std::any_of(taken.begin(), taken.end(), [&](const auto& row) { return row.id == fleet.id && row.owner == taken.front().owner; }))
                    merged = false;
            }
            if (!merged) seen += ", not merged";
            return sent && merged;
        };
        std::string seen;
        const auto own = click("MOVE_OWN");
        const bool own_moved = moved(own_before, source, away, true, seen);
        expect(own_moved && own == "applied",
            "WST-43 the local player's fleets merge and leave for the destination (" + own + "; " + seen + ")");
        const auto other = click("MOVE_ENEMY");
        const bool other_moved = moved(other_before, enemy_source, enemy_away, false, seen);
        expect(other_moved && other == "applied",
            "WST-43 the enemy filter orders another owner's fleet (" + other + "; " + seen + ")");
        const auto recording = game.record();
        const auto bytes = must(gc::write_replay(recording));
        auto copy = must(cp::GameSession::from_replay(must(gc::parse_replay(bytes))));
        must(install(copy));
        while (copy.completed_tick() < recording.final_tick_count) must(copy.step(executor));
        expect(copy.galaxy().state_sha256() == game.galaxy().state_sha256(), "WST-43 a replay moves the same fleets");
        if (workers == 1) baseline = hashes;
        else expect(hashes == baseline, "WST-43 the fleet orders are equal on 1/2/4/8 workers");
    }
}

// WST-42 ENABLE_INVASION on an installed campaign: the planet's flag, its save in between and the replay of the journal.
void invasion_story_hooks(const Installed& installed) {
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto config = root.game()->record().setup;
    const auto player = installed.player_of(plan, "Underworld");
    const auto seat = std::find_if(config.seats.begin(), config.seats.end(), [&](const auto& row) { return row.player == player; });
    const auto& locations = plan.locations();
    const auto named = std::find_if(locations.begin(), locations.end(), [&](const auto& location) {
        return location.planet && std::count_if(locations.begin(), locations.end(),
            [&](const auto& other) { return other.original_type == location.original_type; }) == 1;
    });
    expect(seat != config.seats.end() && named != locations.end(), "the stock Consortium campaign supplies a seat and a planet");
    if (seat == config.seats.end() || named == locations.end()) return;
    const auto reward = [&](std::string name, std::string target, std::vector<std::string> flag = {}) {
        st::EventDef event; event.name = name; event.type = "STORY_CLICK_GUI"; event.params[0] = {name};
        event.reward_type = "ENABLE_INVASION"; event.reward_params[0] = {std::move(target)}; event.reward_params[1] = std::move(flag);
        return event;
    };
    st::SubPlotDef plot; plot.name = "InvasionPolicy.xml"; plot.owner = player; plot.active = true;
    plot.events = {reward("LOCK", named->original_type, {"0"}), reward("UNLOCK", named->original_type),
        reward("LOCK_AGAIN", named->original_type, {"0"}), reward("MISSING", "UNKNOWN_PLANET", {"0"}), reward("WORD_FLAG", named->original_type, {"bad"})};
    const auto configure = [&](cp::GameSession& fresh) -> eawr::core::Result<void> {
        if (auto story = fresh.install_story({}, {{player, "InvasionPolicy.xml"}}, {plot}); !story) return story;
        return cp::bind_story_rewards(fresh, plan, installed.data);
    };
    const auto disabled = [&](const cp::GameSession& session) {
        std::vector<gc::PlanetId> rows;
        for (const auto& row : session.galaxy().snapshot()->planet_access()->planets) if (row.invasion_disabled) rows.push_back(row.planet);
        return rows;
    };
    const std::vector<gc::PlanetId> locked{named->planet->id}, none;
    eawr::platform::ThreadWorkerAdapter executor(1);
    auto game = must(cp::GameSession::create(config));
    must(configure(game));
    std::uint64_t sequence{};
    const auto click = [&](cp::GameSession& session, const char* name, bool applied) {
        must(session.submit({{session.completed_tick(), seat->seat_id, ++sequence}, gc::GuiClick{name}}));
        const auto tick = must(session.step(executor));
        expect(tick.story_triggers.size() == 1 && (tick.story_triggers[0].outcome == "applied") == applied,
            std::string("ENABLE_INVASION reward outcome: ") + name);
    };
    click(game, "LOCK", true);
    expect(disabled(game) == locked, "ENABLE_INVASION 0 disables invasion of the named planet only");
    const auto identities = eawr::checkpoint::game_identities(config);
    eawr::checkpoint::GameLoadOptions load; load.configure_session = configure;
    auto restored = must(eawr::checkpoint::load_game_checkpoint(must(eawr::checkpoint::save_game_checkpoint(game, identities)), identities, load, executor));
    expect(disabled(restored.session) == locked && restored.session.state_sha256() == game.state_sha256(), "a save keeps the disabled planet");
    click(game, "MISSING", false);
    expect(disabled(game) == locked, "a declined ENABLE_INVASION changes nothing");
    click(game, "WORD_FLAG", true);
    expect(disabled(game) == locked, "a flag without a number reads as 0 and keeps the planet closed");
    click(game, "UNLOCK", true);
    expect(disabled(game) == none, "ENABLE_INVASION without a flag enables invasion again");
    click(game, "LOCK_AGAIN", true);
    const auto recording = game.record();
    auto copy = must(cp::GameSession::from_replay(recording));
    must(cp::bind_story_rewards(copy, plan, installed.data));
    bool opened = false;
    std::size_t changes = 0;
    for (auto last = disabled(copy); copy.completed_tick() < recording.final_tick_count;) {
        must(copy.step(executor));
        const auto now = disabled(copy);
        if (now != last) { ++changes; opened = opened || now.empty(); last = now; }
    }
    expect(changes == 3 && opened && disabled(copy) == locked && copy.galaxy().state_sha256() == game.galaxy().state_sha256(),
        "the journal replays the disable, the enable and the second disable");
}

// The FoC story campaign's opening: its first mission (a land battle) is played as won (WST-116), so the story closes the
// mission, sets the mission's win flag, pays the starting credits and starts the corruption tutorial, whose speech lines end
// as a viewer without audio ends them (WST-109).
void story_campaign_opening() {
    const Installed installed("Full_Story_Campaign_Underworld");
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    auto* game = root.game();
    expect(game && game->story_engine(), "the story campaign installs its plot");
    if (!game || !game->story_engine()) return;
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    eawr::platform::ThreadWorkerAdapter executor(1);
    std::uint64_t sequence{}, spoken{};
    std::vector<std::string> notes;
    for (int i = 0; i < 900; ++i) {
        const auto& lines = game->story_engine()->speech().lines;
        if (!lines.empty()) {
            must(game->submit({{game->completed_tick(), human, ++sequence}, gc::StorySpeechDone{lines.front().line}}));
            ++spoken;
        }
        const auto tick = must(game->step(executor));
        for (const auto& row : tick.diagnostics) notes.push_back(row.message);
    }
    const auto& story = *game->story_engine();
    constexpr std::string_view plot = "Story_Campaign_Underworld.xml";
    for (const char* event : {"UNDERWORLD_ACTI_M01_LOAD", "M01_PLAYER_CLOSES_MISSION_END_SCREEN", "UNDERWORLD_SET_STARTING_CASH",
             "UNDERWORLD_ACTI_M01_COMPLETED", "CORRUPTION_TUTORIAL_DIALOG_00", "CORRUPTION_TUTORIAL_DIALOG_04A",
             "UNDERWORLD_CORRUPTION_TUTORIAL_TASK_TEXT_00"})
        expect(story.triggered(plot, event), std::string("WST-116: the opening reaches ") + event);
    expect(story.flag("Underworld_Mission_01_Win") == std::optional<std::int64_t>(1), "WST-116: the skipped mission sets its own win flag");
    expect(spoken >= 4, "WST-109: the tutorial's speech lines end and the next ones follow");
    expect(std::any_of(notes.begin(), notes.end(), [](const auto& text) { return text.find("WST-116") != std::string::npos; }),
        "WST-116: the skip is reported");
    // WGUI-130/WST-42: the opening reveals the act's planets to the local player and restricts Mandalore.
    std::map<std::string, gc::PlanetId> planets;
    for (const auto& location : plan.locations()) if (location.planet) planets.emplace(location.original_type, location.planet->id);
    const auto snapshot = game->galaxy().snapshot();
    const auto access = [&](std::string_view name) -> std::optional<gc::PlanetAccess> {
        const auto at = planets.find(std::string(name));
        if (at == planets.end() || !snapshot->planet_access()) return std::nullopt;
        for (const auto& row : snapshot->planet_access()->planets) if (row.planet == at->second) return row;
        return std::nullopt;
    };
    const auto discovered = [&](std::string_view name) {
        const auto at = planets.find(std::string(name));
        if (at == planets.end() || !snapshot->observer()) return false;
        for (const auto& row : snapshot->observer()->records)
            if (row.player == snapshot->observer()->solo_reference_human && row.planet == at->second) return row.discovered;
        return false;
    };
    for (const char* name : {"Honoghr_Story", "Kessel", "Ryloth", "Shola", "NalHutta_Story"}) {
        const auto row = access(name);
        expect(row && row->local_revealed == std::optional<bool>(true) && discovered(name),
            std::string("WGUI-130: REVEAL_PLANET discovers ") + name + " for the local player");
    }
    const auto mandalore = access("Mandalore_Story");
    expect(mandalore && mandalore->restricted, "WST-42: SET_PLANET_RESTRICTED restricts Mandalore until the piracy mission");
    for (const char* name : {"Kuat", "Mandalore_Story", "Saleucami"}) {
        const auto row = access(name);
        expect(row && row->invasion_disabled, std::string("WST-42: the act's opening disables invasion of ") + name);
    }
    const auto kessel = access("Kessel");
    expect(kessel && !kessel->invasion_disabled, "WST-42: invasion of a planet the story does not name stays enabled");
}
} // namespace

int case_galactic_story_engine_stock_tests() {
    try {
        const Installed installed;
        plots_per_faction(installed);
        session(installed);
        corruption_story_hooks(installed);
        story_invasion(installed);
        story_fleet_move(installed);
        invasion_story_hooks(installed);
        story_campaign_opening();
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
