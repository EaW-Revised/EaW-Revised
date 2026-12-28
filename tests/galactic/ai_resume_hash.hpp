#pragma once

// A stock campaign with galactic AI players, changed by the caller, saved at one tick, loaded, and compared by state hash with the
// campaign that kept running. For what the AI remembers for the session only: it may not reach the saved and hashed AI state.
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "eawr/vfs/vfs.hpp"
#include "galactic_support.hpp"
#include "ai_campaign_gate.hpp"
#include "../../src/campaign/galactic_ai_usability.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/core/degradation_ledger.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/platform/sim_workers.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace galactic_ai_resume {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace ga = eawr::script::foc::galactic_ai;
namespace ck = galactic_campaign_gate::ck;
namespace ledger = eawr::core::degradation;
using eawr::testing::must;

struct Change {
    std::uint64_t save_tick{65}, end_tick{130}; // the run after the save covers the windows whose publications a load raises again
    std::function<void(eawr::data::galactic::GalacticData&)> data{};
    std::function<void(cp::CampaignSetupServices&)> services{};
    std::function<void(cp::GalacticAiRuntimeSetup&)> ai{};
    std::function<void(const cp::GalacticAiRuntimeSetup&, std::uint64_t tick)> before_tick{};
};
struct Outcome {
    std::map<std::string, std::uint64_t> kept, loaded; // distinct ledger objects by code: the campaign that ran on, the loaded one
    std::uint64_t differing{}, first{};
};

inline std::filesystem::path game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) throw std::runtime_error("installed campaign gate requires EAWR_EAW_GAME_ROOT");
    return std::filesystem::path(std::move(*root));
}

// The distinct objects the ledger holds per code; the ledger forgets them.
inline std::map<std::string, std::uint64_t> take_ledger() {
    std::map<std::string, std::uint64_t> out;
    for (const auto& row : ledger::snapshot().classes) out[row.code] += row.objects;
    ledger::reset_for_tests();
    return out;
}

inline Outcome run(const ga::AsyncSchedule& schedule, const Change& change) {
    constexpr std::size_t workers = 4;
    const auto root = game_root();
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, root / folder / "Data")).mount);
    auto files = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(files, eawr::data::Profile::foc));
    auto data = must(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    if (change.data) change.data(data);
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    constexpr std::string_view campaign = "Sandbox_Equal_Footing_Underworld";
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
    std::vector<std::string> originals; for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    for (const auto& name : originals) options.types.push_back({options.types.size() + 1, name});
    const auto plan = must(cp::plan_live_campaign_setup(files, data, types, campaign, options, "Normal_Default"));
    const auto* fog = data.constant("AIUsesFogOfWarGalactic");
    galactic_campaign_gate::check(fog, "the stock AI fog policy exists");
    const auto prepared = must(cp::prepare_stock_galactic_ai_runtime(files, loaded.catalog, data, types, plan, {},
        std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers),
        eawr::data::retail::boolean(fog->text).value(), gc::galactic_max_objects, gc::galactic_max_objects, "Normal_Default",
        ga::retail_service_periods, schedule));
    const auto changed = std::make_shared<cp::GalacticAiRuntimeSetup>(*prepared);
    if (change.ai) change.ai(*changed);
    const std::shared_ptr<const cp::GalacticAiRuntimeSetup> setup = changed;
    galactic_campaign_gate::check(!setup->lifecycle.players.empty(), "the stock campaign has AI players");
    auto services = must(cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default"));
    if (change.services) change.services(services);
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
    // No runtime observer: an observed runtime keeps the window body off the lane thread.
    auto factory = must(cp::stock_galactic_ai_providers(setup, services.stock_starting_forces, space, std::move(queries), {}, [](const auto&) {}));
    eawr::platform::CampaignServiceConfiguration configuration;
    configuration.configure = [&](auto& game) { return cp::configure_live_campaign_conflicts(game, files, loaded.catalog, data, types, plan, space); };
    configuration.restore.configure_session = configuration.configure;
    configuration.restore.content = [space](const auto& conflict) { return space->content(conflict); };
    must(cp::configure_galactic_ai_runtime(configuration, setup, std::move(factory)));
    must(configuration.configure(*root_owner.game()));
    must(configuration.configure_native_ai(*root_owner.game()));
    const auto identities = ck::game_identities(root_owner.game()->galaxy().setup());

    Outcome out;
    std::vector<std::uint8_t> bytes;
    std::map<std::uint64_t, std::string> hashes;
    ledger::reset_for_tests();
    for (std::uint64_t tick = 1; tick <= change.end_tick; ++tick) {
        if (change.before_tick) change.before_tick(*setup, tick);
        hashes.emplace(tick, must(root_owner.game()->step(*setup->executor)).state_hash.get());
        if (tick == change.save_tick) bytes = must(ck::save_game_checkpoint(*root_owner.game(), identities));
    }
    out.kept = take_ledger();
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    auto restored = must(ck::load_game_checkpoint(bytes, identities, configuration.restore, executor));
    for (auto next = change.save_tick + 1; next <= change.end_tick; ++next)
        if (must(restored.session.step(executor)).state_hash.get() != hashes.at(next)) { if (!out.differing++) out.first = next; }
    out.loaded = take_ledger();
    return out;
}

// The case under the standard schedule and under the one a player's campaign runs (the lane thread).
template<class Case> void on_both_schedules(Case&& run_case) {
    run_case("standard", ga::standard_async_schedule);
    eawr::platform::configure_galactic_ai_lane_executor();
    run_case("lane", ga::lane_async_schedule);
    cp::set_galactic_ai_lane_executor_factory({});
}
} // namespace galactic_ai_resume
