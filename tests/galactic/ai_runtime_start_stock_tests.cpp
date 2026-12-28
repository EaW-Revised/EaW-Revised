#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "../support/env.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
// #7128 regression: a real galactic campaign start installs the tactical AI globals and the galactic freestore bindings on
// one scheduler; both once registered Find_First_Object, so every campaign start died with EAWR-SCRIPT-0210 (duplicate binding).
// This starts the stock campaign through the production native-AI path and steps it, so a binding clash fails here.
#include "galactic_support.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "ai_campaign_gate.hpp"
#include "eawr/script/foc/galactic_ai_state.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/game.hpp"
#include "galactic_ai_world.hpp"
#include "galactic_ai_actions.hpp"
#include "../../src/campaign/galactic_ai_usability.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/data/retail_values.hpp"
using eawr::testing::must;

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace ga = eawr::script::foc::galactic_ai;

std::filesystem::path game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) throw std::runtime_error("installed campaign start requires EAWR_EAW_GAME_ROOT");
    return std::filesystem::path(std::move(*root));
}

int run_all() {
    std::cout << "CTEST_FULL_OUTPUT\n";
    const auto root = game_root();
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    auto files = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    const auto data = must(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    constexpr std::string_view campaign = "Sandbox_Equal_Footing_Underworld";
    {
        // The AI's file-only inputs are loaded once per catalog and view, and a shared load is the own load.
        const auto own = must(cp::load_galactic_ai_definitions(files));
        const auto first = must(cp::shared_galactic_ai_definitions(files, loaded.catalog));
        galactic_campaign_gate::check(first == must(cp::shared_galactic_ai_definitions(files, loaded.catalog)),
            "the same catalog and view share one load of the AI definitions");
        galactic_campaign_gate::check(first->xml_paths == own.xml_paths && first->xml == own.xml && first->skipped_files == own.skipped_files
                && first->modules == own.modules && first->plans == own.plans,
            "the shared AI definitions equal an own load");
        const auto reloaded = must(eawr::data::load_catalog(files, eawr::data::Profile::foc));
        galactic_campaign_gate::check(first != must(cp::shared_galactic_ai_definitions(files, reloaded.catalog)),
            "a new catalog loads its own AI definitions");
    }
    const auto* source = data.campaign(campaign);
    galactic_campaign_gate::check(source && source->starting_active_player == "Underworld", "the stock campaign has its authored human seat");
    cp::CampaignSetupOptions options; options.forced_seed = 1;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        const bool human = faction.name == source->starting_active_player;
        options.players.push_back({{id, id, 0}, faction.name, true});
        options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
        if (human) options.solo_reference_human = id;
    }
    options.debug_commands = true; // the owner change at the end of the run
    std::vector<std::string> originals; for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    for (const auto& name : originals) options.types.push_back({options.types.size() + 1, name});
    const auto plan = must(cp::plan_live_campaign_setup(files, data, types, campaign, options, "Normal_Default"));
    const auto* fog = data.constant("AIUsesFogOfWarGalactic");
    galactic_campaign_gate::check(fog, "the stock AI fog policy exists");
    const auto setup = must(cp::prepare_stock_galactic_ai_runtime(files, loaded.catalog, data, types, plan, {},
        std::make_shared<eawr::platform::ThreadWorkerAdapter>(2),
        eawr::data::retail::boolean(fog->text).value(), gc::galactic_max_objects, gc::galactic_max_objects, "Normal_Default",
        ga::retail_service_periods, ga::standard_async_schedule));
    galactic_campaign_gate::check(!setup->lifecycle.players.empty(), "the stock campaign has AI players");
    {
        // #8877 (GOL-19): query vocabulary and unplaced types follow the loaded scripts, and content identity hashes
        // the unplaced list exactly when it exists. #9471 loads the scoring host even without plot Lua, so stock may
        // request vocabulary through the library and story module scan.
        const bool object_reason = setup->object_scripts && !setup->object_scripts->types().empty();
        const bool story_reason = setup->story_scripts && setup->story_scripts->uses_object_query();
        const bool unplaced = !setup->story_players.unplaced_types.empty();
        galactic_campaign_gate::check(unplaced == (object_reason || story_reason),
            "the unplaced types are built exactly when object scripts or a story module name the query");
        galactic_campaign_gate::check((setup->story_players.object_query_catalog != nullptr) == story_reason,
            "the story host gets the query vocabulary exactly when a story module names the call");
        galactic_campaign_gate::check((setup->content_identity_detail.find("unplaced-types=") != std::string::npos) == unplaced,
            "the content identity hashes the unplaced types exactly when the list exists");
    }
    auto observed = std::make_shared<galactic_campaign_gate::Observations>();
    const auto services = must(cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default"));
    auto root_owner = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(files, loaded.catalog, data, types, plan));
    const auto usability = must(cp::prepare_stock_galactic_ai_usability(data, plan, setup->perception));
    cp::GalacticAiStockQueryFactory queries = [usability] {
        auto provider = std::make_shared<cp::GalacticAiUsabilityProvider>(usability);
        cp::GalacticAiStockQueries out;
        out.usability = [provider](auto who, const auto& snapshot, auto planet) { return provider->usability(who, snapshot, planet); };
        out.connectivity_publication = [provider](const auto& parent, auto& world, auto& engine, const auto& pool) { return provider->connectivity_publication(parent, world, engine, pool); };
        out.movement = [provider](auto who, const auto& snapshot, const auto& world, const auto& engine, const auto& pool) { return provider->movement(who, snapshot, world, engine, pool); };
        out.external.emplace("GALACTIC_USABILITY", std::move(provider));
        return eawr::core::Result<cp::GalacticAiStockQueries>::success(std::move(out));
    };
    auto factory = must(cp::stock_galactic_ai_providers(setup, services.stock_starting_forces, space, std::move(queries),
        [observed](auto view) { observed->runtimes.push_back(std::move(view)); },
        [observed](const auto& notice) { observed->battle(notice); }));
    eawr::platform::CampaignServiceConfiguration configuration;
    configuration.configure = [&](auto& game) { return cp::configure_live_campaign_conflicts(game, files, loaded.catalog, data, types, plan, space); };
    configuration.restore.configure_session = configuration.configure;
    configuration.restore.content = [space](const auto& conflict) { return space->content(conflict); };
    must(cp::configure_galactic_ai_runtime(configuration, setup, std::move(factory)));
    must(configuration.configure(*root_owner.game()));
    // The failing step: installing the native AI builds the galactic scripts, and a duplicate binding fails right here.
    must(configuration.configure_native_ai(*root_owner.game()));
    galactic_campaign_gate::check(observed->runtimes.size() == 1, "the stock campaign start owns one galactic AI runtime");
    // #8911/#8947: the production runtime binds the stale-actor reconcile next to its reference validator, so a saved retained
    // actor the world no longer holds is dropped on load there (stub-validator fixtures leave it unbound).
    {
        const auto started = observed->runtimes.front().actions.lock();
        galactic_campaign_gate::check(started && started->qualified_freestore_available() && started->reconciles_stale_freestore(),
            "the stock galactic AI binds the stale-actor reconcile with its freestore reference validator");
    }
    for (std::uint64_t tick = 1; tick <= 8; ++tick) must(root_owner.game()->step(*setup->executor));
    std::cout << "GCAI-RUNTIME-START stock campaign started and stepped 8 ticks" << std::endl;

    // #7457: perception evaluated on the exact save tick survives a disk save and load. Step to the first tick on which the
    // stock AI caches a connectivity row (IsConnectedTo and the other connectivity tokens), then save on that tick and on
    // every tick of the async window after it (a route refresh inside a window must not make the uninterrupted run drop rows
    // that a resumed run keeps). The first save loads on 1/2/4/8 workers, every later one on 1 worker; each branch steps
    // next to the uninterrupted run and keeps equal perception bytes, native components and state hash.
    auto& game = *root_owner.game();
    const auto view = observed->runtimes.front();
    const auto connectivity_rows_on_this_tick = [&] {
        const auto world = view.world.lock();
        galactic_campaign_gate::check(static_cast<bool>(world), "the control runtime keeps its perception world");
        const auto state = world->state();
        return static_cast<std::size_t>(std::count_if(state.cache.begin(), state.cache.end(), [&](const auto& row) {
            return row.frame == game.completed_tick() && eawr::script::foc::ai::galactic_connectivity_token(row.key.tokens);
        }));
    };
    std::size_t first_rows = connectivity_rows_on_this_tick();
    while (first_rows == 0 && game.completed_tick() < 900) {
        must(game.step(*setup->executor));
        first_rows = connectivity_rows_on_this_tick();
    }
    galactic_campaign_gate::check(first_rows > 0, "the stock AI caches a connectivity row on some tick of the first 900");
    const auto first_saved_tick = game.completed_tick();
    const auto natives = [](const cp::GameSession& session) { return must(session.save_galactic_ai()).state->components; };
    const auto identities = eawr::checkpoint::game_identities(game.galaxy().setup());
    struct Branch {
        std::uint64_t saved_tick{};
        std::size_t workers{};
        std::unique_ptr<eawr::platform::ThreadWorkerAdapter> executor;
        eawr::checkpoint::GameRestore restore;
        cp::GalacticAiRuntimeView runtime;
        std::uint64_t compared{};
    };
    std::list<Branch> branches;
    std::set<std::uint64_t> saved_ticks;
    std::size_t finished{};
    const auto save_and_load = [&](const auto& worker_counts) {
        const auto bytes = must(eawr::checkpoint::save_game_checkpoint(game, identities));
        const auto saved_natives = natives(game);
        for (const auto workers : worker_counts) {
            auto executor = std::make_unique<eawr::platform::ThreadWorkerAdapter>(workers);
            auto restored = must(eawr::checkpoint::load_game_checkpoint(bytes, identities, configuration.restore, *executor));
            galactic_campaign_gate::check(must(eawr::checkpoint::save_game_checkpoint(restored.session, identities)) == bytes,
                "a load reproduces the saved checkpoint bytes (tick " + std::to_string(game.completed_tick()) + ")");
            galactic_campaign_gate::check(natives(restored.session) == saved_natives,
                "a load reproduces the saved perception and native bytes (tick " + std::to_string(game.completed_tick()) + ")");
            {
                const auto loaded = observed->runtimes.back().actions.lock();
                galactic_campaign_gate::check(loaded && loaded->reconciles_stale_freestore(),
                    "a loaded stock galactic AI binds the stale-actor reconcile too (tick " + std::to_string(game.completed_tick()) + ")");
            }
            branches.push_back({game.completed_tick(), workers, std::move(executor), std::move(restored), observed->runtimes.back(), 0});
        }
    };
    // On a mismatch, name what differs before the check fails: the native components, then the perception rows.
    const auto report_difference = [&](const Branch& branch, const auto& left, const auto& right) {
        std::cout << "GCAI-RESTORE-DIFF saved_tick=" << branch.saved_tick << " tick=" << game.completed_tick() << " workers=" << branch.workers << '\n';
        for (const auto& [name, bytes] : left) {
            const auto other = right.find(name);
            if (other == right.end() || other->second != bytes)
                std::cout << "GCAI-RESTORE-DIFF native=" << name << " control_bytes=" << bytes.size()
                          << " resumed_bytes=" << (other == right.end() ? 0 : other->second.size()) << '\n';
        }
        const auto left_world = view.world.lock(); const auto right_world = branch.runtime.world.lock();
        if (!left_world || !right_world) return;
        const auto rows = [](const eawr::script::foc::ai::GalacticPerceptionState& state) {
            std::map<std::string, std::string> out;
            for (const auto& row : state.cache) {
                std::string key = "cache p" + std::to_string(row.key.player) + " planet" + std::to_string(row.key.planet) + " ";
                for (const auto& token : row.key.tokens) key += token + ".";
                for (const auto& binding : row.key.bindings) key += " " + binding.parameter;
                out[key] += " v" + std::to_string(row.value.repr) + " f" + std::to_string(row.frame) + " i" + std::to_string(row.interval.repr) + "|";
            }
            for (const auto& row : state.visibility)
                out["visibility p" + std::to_string(row.player) + " planet" + std::to_string(row.planet) + " mask" + std::to_string(row.mask)]
                    += " visible" + std::to_string(row.visible) + " observed" + std::to_string(row.last_observed) + "|";
            for (const auto& row : state.flags) out["flag p" + std::to_string(row.player) + " planet" + std::to_string(row.planet) + " " + row.name] += "set|";
            for (const auto& row : state.hints) out["hint p" + std::to_string(row.player) + " " + row.planet + " " + row.name] += " v" + std::to_string(row.value.repr) + "|";
            for (const auto& row : state.space_conflicts)
                out["conflict p" + std::to_string(row.player) + " planet" + std::to_string(row.planet)] += " f" + std::to_string(row.frame) + "|";
            return out;
        };
        const auto left_rows = rows(left_world->state()); const auto right_rows = rows(right_world->state());
        std::size_t shown{};
        for (const auto& [key, value] : left_rows) {
            const auto other = right_rows.find(key);
            if (other != right_rows.end() && other->second == value) continue;
            if (shown++ < 24) std::cout << "GCAI-RESTORE-DIFF " << key << " control=" << value << " resumed=" << (other == right_rows.end() ? "-" : other->second) << '\n';
        }
        for (const auto& [key, value] : right_rows)
            if (!left_rows.contains(key) && shown++ < 32) std::cout << "GCAI-RESTORE-DIFF " << key << " control=- resumed=" << value << '\n';
        std::cout << "GCAI-RESTORE-DIFF rows control=" << left_rows.size() << " resumed=" << right_rows.size() << " differing=" << shown << std::endl;
    };
    constexpr std::uint64_t window_saves = 16;   // the first save tick and every tick of the async window after it
    constexpr std::uint64_t compared_ticks = 30; // per branch: past the next async publication, where the AI-owned digests surface
    const std::array<std::size_t, 1> one_worker{1};
    // #8952: the integrity check accepts the restore's own documented drop of a stale AI actor; it must still refuse every other
    // difference. A saved game whose AI section, or whose multiplayer-resume section, was changed by one byte and sealed again does
    // not load; the untouched save does.
    {
        namespace ck = eawr::checkpoint;
        const auto untouched = must(ck::save_game_checkpoint(game, identities));
        const auto loads = [&](const std::vector<std::uint8_t>& file) {
            eawr::platform::ThreadWorkerAdapter executor(1);
            return static_cast<bool>(ck::load_game_checkpoint(file, identities, configuration.restore, executor));
        };
        const auto tampered = [&](ck::SectionId id, std::size_t offset_from_end) {
            auto parsed = must(ck::parse_checkpoint(untouched));
            bool touched = false;
            for (auto& section : parsed.sections)
                if (section.id == static_cast<std::uint16_t>(id) && section.bytes.size() > offset_from_end) {
                    section.bytes[section.bytes.size() - 1 - offset_from_end] ^= 0x01; touched = true;
                }
            return std::pair{touched, must(ck::write_checkpoint(parsed))};
        };
        galactic_campaign_gate::check(loads(untouched), "the untouched save loads (control for the tamper checks)");
        const auto ai_flip = tampered(ck::SectionId::galactic_ai, 0);
        galactic_campaign_gate::check(ai_flip.first && !loads(ai_flip.second), "an AI section changed by one byte, sealed again, does not load");
        const auto ai_middle = tampered(ck::SectionId::galactic_ai, 4096);
        galactic_campaign_gate::check(ai_middle.first && !loads(ai_middle.second), "an AI section changed by one byte inside its state does not load");
        const auto resume_flip = tampered(ck::SectionId::multiplayer_resume, 20);
        if (resume_flip.first) galactic_campaign_gate::check(!loads(resume_flip.second), "a resume section changed by one byte, sealed again, does not load");
        std::cout << "GCAI-RUNTIME-START tamper checks: ai=" << ai_flip.first << " ai_state=" << ai_middle.first << " resume=" << resume_flip.first << std::endl;
    }
    save_and_load(eawr::platform::determinism_worker_counts());
    while (!branches.empty()) {
        const auto control = must(game.step(*setup->executor));
        const auto control_natives = natives(game);
        for (auto& branch : branches) {
            const auto resumed = must(branch.restore.session.step(*branch.executor));
            const auto where = " (saved " + std::to_string(branch.saved_tick) + ", tick " + std::to_string(game.completed_tick()) + ", "
                + std::to_string(branch.workers) + " workers)";
            const auto resumed_natives = natives(branch.restore.session);
            if (resumed_natives != control_natives || resumed.state_hash.get() != control.state_hash.get())
                report_difference(branch, control_natives, resumed_natives);
            galactic_campaign_gate::check(resumed_natives.at("GALACTIC_PERCEPTION") == control_natives.at("GALACTIC_PERCEPTION"),
                "resumed perception bytes equal the uninterrupted run" + where);
            galactic_campaign_gate::check(resumed_natives == control_natives, "resumed native components equal the uninterrupted run" + where);
            galactic_campaign_gate::check(resumed.state_hash.get() == control.state_hash.get(), "resumed state hash equals the uninterrupted run" + where);
            ++branch.compared;
        }
        // The continuation contract is the state hash above (as in the campaign gate). Whole checkpoints are not compared:
        // the session section also carries the run's own history, which a resumed run does not have. The AI's section must match.
        const auto retire = [&](Branch& branch) {
            if (branch.compared < compared_ticks) return false;
            const auto control_bytes = must(eawr::checkpoint::save_game_checkpoint(game, identities));
            const auto control_sections = must(eawr::checkpoint::parse_checkpoint(control_bytes));
            const auto resumed_bytes = must(eawr::checkpoint::save_game_checkpoint(branch.restore.session, identities));
            const auto resumed_sections = must(eawr::checkpoint::parse_checkpoint(resumed_bytes));
            bool ai_section_seen = false;
            for (const auto& section : control_sections.sections) {
                if (eawr::checkpoint::section_name(section.id) != "galactic-ai") continue;
                const auto other = std::find_if(resumed_sections.sections.begin(), resumed_sections.sections.end(),
                    [&](const auto& row) { return row.id == section.id; });
                ai_section_seen = true;
                galactic_campaign_gate::check(other != resumed_sections.sections.end() && section.bytes == other->bytes,
                    "resumed galactic-ai checkpoint section equals the uninterrupted run (saved " + std::to_string(branch.saved_tick) + ", "
                        + std::to_string(branch.workers) + " workers)");
            }
            galactic_campaign_gate::check(ai_section_seen, "the checkpoint carries a galactic-ai section");
            return true;
        };
        for (auto at = branches.begin(); at != branches.end();)
            if (retire(*at)) { saved_ticks.insert(at->saved_tick); ++finished; at = branches.erase(at); } else ++at;
        if (game.completed_tick() < first_saved_tick + window_saves) save_and_load(one_worker);
    }
    galactic_campaign_gate::check(saved_ticks.size() == window_saves, "every tick of the window was saved and resumed");
    std::cout << "GCAI-RESTORE-CONNECTIVITY first_saved_tick=" << first_saved_tick << " connectivity_rows=" << first_rows
              << " saves=" << saved_ticks.size() << " branches=" << finished << " compared_ticks=" << compared_ticks << std::endl;

    // WGA-513: a change of owner reaches the running AI's evaluators through the production wiring, stamped with its own tick.
    {
        const auto planet = game.galaxy().snapshot()->planets().front();
        const auto human = *options.solo_reference_human;
        const auto changed_at = game.completed_tick();
        must(game.submit({{changed_at, gc::SeatId{human}, 1'000'000},
            gc::DebugSetPlanetOwner{planet.id, planet.owner == human ? gc::PlayerId{human == 1 ? 2U : 1U} : human}}));
        for (int tick = 0; tick < 90; ++tick) must(game.step(*setup->executor));
        const auto world = view.world.lock();
        galactic_campaign_gate::check(static_cast<bool>(world), "the control runtime keeps its perception world");
        const auto stamps = world->state().conversions;
        galactic_campaign_gate::check(std::count_if(stamps.begin(), stamps.end(), [&](const auto& row) {
            return row.planet == planet.id && row.frame == changed_at;
        }) == static_cast<std::ptrdiff_t>(options.players.size()), "every player evaluator holds the change of owner at its tick");
    }
    return galactic_test::failures == 0 ? 0 : 1;
}
}
int case_galactic_ai_runtime_start_tests() { try { return run_all(); } catch (const std::exception& error) { std::cerr << error.what() << std::endl; return 1; } }
