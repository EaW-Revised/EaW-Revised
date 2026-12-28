#include "workshop_mod_folder.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <ostream>
#include <set>
#include <tuple>
#include <vector>
#include <cstddef>
#include <string_view>
#include <string>
#include <optional>
#include "../support/env.hpp"
#include "eawr/vfs/vfs.hpp"
#include "../support/result.hpp"
// #3944: seeded idle-human day run of the stock Underworld AI (Sandbox_Equal_Footing_Empire, Underworld is an AI seat).
// Observation first: per-player production by authored type, credit track, funding categories, hostile moves.
#include "galactic_support.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "ai_campaign_gate.hpp"
#include "galactic_ai_outbox_state.hpp"
#include "eawr/script/foc/galactic_ai_write_probe.hpp"
#include "../../src/campaign/galactic_ai_lane_inbox.hpp"
#include "../../src/campaign/galactic_ai_usability.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/core/gc_profile.hpp"
#include "eawr/data/retail_values.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <utility>
using eawr::testing::must;

namespace {
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
using namespace galactic_test;

struct MissingWorkshopMod : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::filesystem::path game_root() {
    auto root = eawr::testing::game_root(eawr::testing::EmptyEnvironment::present);
    if (!root) throw std::runtime_error("installed campaign gate requires EAWR_EAW_GAME_ROOT");
    return std::filesystem::path(std::move(*root));
}
struct Result {
    std::string hash;                     // state hash at the last tick, for the 1/2/4/8 worker equality
    std::map<std::string, std::uint64_t> counters;
    std::size_t refusal_rows{};           // distinct (player, name) refusal counters the engine published
    std::vector<std::string> tick_hashes; // the session hash after every tick (async step 3 exit: late inline equals early inline)
    // Diagnostic for a late-inline difference: the saved native components after ticks 16 and 20 (the first window adopted), and the
    // composed per-tick digests of the first 64 ticks.
    std::map<std::uint64_t, std::map<std::string, std::vector<std::uint8_t>>> probe_saves;
    std::vector<std::string> early_digests;
};
// `observe` turns the engine's refusal counters on (gc_profile::enabled); off, they must stay empty.
Result run(std::uint64_t ticks, std::size_t workers, std::string_view campaign_name, bool report, bool probe = false, bool observe = true,
    std::optional<eawr::script::foc::galactic_ai::AsyncSchedule> schedule = std::nullopt) {
    eawr::gc_profile::enabled.store(observe);
    const auto root = game_root();
    const auto mod_id = eawr::testing::environment("EAWR_AI_DAY_MOD_ID");
    std::vector<eawr::vfs::LayerRoot> layers;
    if (mod_id) {
        const auto folder = galactic_test::workshop_mod_folder(*mod_id, root);
        if (!folder.empty()) layers = eawr::vfs::mod_chain_roots(folder);
        if (layers.empty()) throw MissingWorkshopMod("AI day requires installed workshop mod " + *mod_id);
    }
    layers.emplace_back("expansion", root / "corruption" / "Data");
    layers.emplace_back("base", root / "GameData" / "Data");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (auto& layer : must(eawr::vfs::resolve_manifest_chain(layers))) mounts.push_back(std::move(layer.mount));
    auto files = must(eawr::vfs::Vfs::mount(mounts));
    const auto loaded = must(eawr::data::load_catalog(files, mod_id ? eawr::data::Profile::remake : eawr::data::Profile::foc));
    const auto data = must(eawr::data::galactic::load_galactic_data(files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    const auto* source = data.campaign(campaign_name);
    galactic_campaign_gate::check(source != nullptr, "day campaign exists");
    cp::CampaignSetupOptions options; options.forced_seed = 1;
    std::map<gc::PlayerId, std::string> names;
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(options.players.size() + 1);
        const bool human = faction.name == source->starting_active_player;
        options.players.push_back({{id, id, 0}, faction.name, true}); names[id] = faction.name;
        options.seats.push_back({gc::SeatId{id}, id, human ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, human ? id : 0});
        if (human) options.solo_reference_human = id;
    }
    std::vector<std::string> originals; for (const auto& type : types.types) originals.push_back(type.name);
    std::sort(originals.begin(), originals.end());
    std::map<gc::TypeId, std::string> type_names, type_classes;
    for (const auto& name : originals) {
        options.types.push_back({options.types.size() + 1, name});
        const auto id = static_cast<gc::TypeId>(options.types.size());
        type_names[id] = name;
        if (const auto* type = types.find(name)) type_classes[id] = type->object_class;
    }
    const auto plan = must(cp::plan_live_campaign_setup(files, data, types, campaign_name, options, "Normal_Default"));
    const auto* fog = data.constant("AIUsesFogOfWarGalactic");
    galactic_campaign_gate::check(fog, "stock AI fog policy exists");
    const auto setup = must(cp::prepare_stock_galactic_ai_runtime(files, loaded.catalog, data, types, plan, {},
        std::make_shared<eawr::platform::ThreadWorkerAdapter>(workers),
        eawr::data::retail::boolean(fog->text).value(), gc::galactic_max_objects, gc::galactic_max_objects, "Normal_Default",
        eawr::script::foc::galactic_ai::retail_service_periods, schedule.value_or(galactic_campaign_gate::test_schedule())));
    auto observed = std::make_shared<galactic_campaign_gate::Observations>();
    for (const auto& player : setup->lifecycle.players) observed->players.emplace(player.player, galactic_campaign_gate::PlayerProgress{});
    const auto services = must(cp::prepare_live_campaign_services(files, loaded.catalog, data, types, plan, "Normal_Default"));
    auto root_owner = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(files, loaded.catalog, data, types, plan));
    const auto usability = must(cp::prepare_stock_galactic_ai_usability(data, plan, setup->perception));
    cp::GalacticAiStockQueryFactory queries = [usability] {
        auto provider = std::make_shared<cp::GalacticAiUsabilityProvider>(usability);
        cp::GalacticAiStockQueries out;
        out.usability = [provider](auto player, const auto& snapshot, auto planet) { return provider->usability(player, snapshot, planet); };
        out.connectivity_publication = [provider](const auto& parent, auto& world, auto& engine, const auto& pool) { return provider->connectivity_publication(parent, world, engine, pool); };
        out.movement = [provider](auto player, const auto& snapshot, const auto& world, const auto& engine, const auto& pool) { return provider->movement(player, snapshot, world, engine, pool); };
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
    must(configuration.configure_native_ai(*root_owner.game()));

    Result result;
    std::map<gc::PlayerId, std::map<std::string, std::array<std::uint64_t, 2>>> production; // started, completed per type
    std::map<gc::PlayerId, std::uint64_t> hostile, first_hostile, moves;
    std::map<gc::PlayerId, std::int64_t> peak_credits, final_credits;
    std::map<std::uint64_t, std::pair<gc::PlayerId, std::string>> build_owners;
    std::set<std::tuple<std::uint64_t, std::uint64_t, std::uint64_t>> seen_moves;
    std::map<gc::FleetId, gc::PlayerId> fleet_owners;
    for (const auto& fleet : root_owner.game()->galaxy().snapshot()->fleets()) fleet_owners[fleet.id] = fleet.owner;
    // The corruption readers binary-search these tables by id: setup validation keeps them in ascending planet order.
    const auto initial = root_owner.game()->galaxy().snapshot();
    if (const auto* corruption = initial->economy_corruption())
        galactic_campaign_gate::check(std::is_sorted(corruption->planets.begin(), corruption->planets.end(),
            [](const auto& a, const auto& b) { return a.planet < b.planet; }), "economy corruption planets are in ascending id order");
    std::string last_hash;
    const auto state_report = [&](std::uint64_t tick, const std::shared_ptr<const gc::GalacticSnapshot>& galaxy) {
        const auto& view = observed->runtimes.front();
        const auto engine = view.engine.lock(); const auto funding = view.funding.lock();
        if (const auto& economy = galaxy->player_economy())
            for (const auto& row : economy->players)
                std::cout << "UW_DAY credits tick=" << tick << " player=" << names[row.player] << " credits=" << row.credits.floor_to_integer() << std::endl;
        if (!engine) return;
        if (probe) {
            // Observation only: these reads go through the ordinary perception path and may warm its caches.
            std::uint64_t corrupted{};
            if (const auto* corruption = galaxy->economy_corruption())
                for (const auto& at : corruption->planets) corrupted += at.corruption != gc::corruption_fixture::Type::none;
            std::cout << "UW_DAY probe tick=" << tick << " corrupted_planets=" << corrupted << " transitions=" << galaxy->corruption_transitions().size() << std::endl;
            namespace ai = eawr::script::foc::ai;
            for (const auto& selected : setup->lifecycle.players) {
                const auto* targets = engine->target_list(selected.player);
                std::uint64_t can{}, should{}, unavailable{}, evaluated{};
                for (const auto id : targets ? *targets : std::vector<std::uint64_t>{}) {
                    const auto* target = engine->target(id); if (!target) continue;
                    ++evaluated;
                    const auto can_value = engine->evaluate("CAN_CORRUPT_PLANET", selected.player, target);
                    const auto should_value = engine->evaluate("SHOULD_CORRUPT_PLANET", selected.player, target);
                    if (!can_value || !should_value) { ++unavailable; continue; }
                    can += ai::Real{} < *can_value; should += ai::Real{} < *should_value;
                }
                const auto save = engine->evaluate("SHOULD_SAVE_FOR_CORRUPTION", selected.player, nullptr);
                std::cout << "UW_DAY probe tick=" << tick << " player=" << names[selected.player] << " targets=" << evaluated << " can_corrupt=" << can
                    << " should_corrupt=" << should << " unavailable=" << unavailable << " save_for_corruption="
                    << (save ? (ai::Real{} < *save ? "1" : "0") : "unavailable") << std::endl;
            }
        }
        for (const auto& [key, count] : engine->galactic_refusals())
            std::cout << "UW_DAY unavailable tick=" << tick << " player=" << names[key.first] << " " << key.second << " count=" << count << std::endl;
        for (const auto& selected : setup->lifecycle.players) {
            std::map<std::string, std::uint64_t> definitions;
            for (const auto& goal : engine->galactic_goals(selected.player)) ++definitions[goal.definition.empty() ? "(no plan)" : goal.definition];
            for (const auto& [name, count] : definitions)
                std::cout << "UW_DAY goal tick=" << tick << " player=" << names[selected.player] << " plan=" << name << " count=" << count << std::endl;
            if (!funding) continue;
            const auto ledger = funding->ledger(selected.player); if (!ledger) continue;
            for (const auto& [name, id] : engine->data().goal_categories) {
                const auto found = ledger->categories.find(id); if (found == ledger->categories.end()) continue;
                const auto& category = found->second;
                std::cout << "UW_DAY funding tick=" << tick << " player=" << names[selected.player] << " category=" << name
                    << " weight=" << (category.evaluated_weight ? std::to_string(category.evaluated_weight->raw()) : std::string("unavailable"))
                    << " share_raw=" << category.share.raw() << " available_cash=" << category.available_cash.floor_to_integer() << std::endl;
            }
        }
    };
    for (std::uint64_t tick = 1; tick <= ticks; ++tick) {
        const auto state = must(root_owner.game()->step(*setup->executor));
        result.tick_hashes.push_back(state.state_hash.get());
        if (tick <= 64) {
            std::string line;
            if (const auto composed = observed->runtimes.front().state.lock())
                if (auto digests = composed->sync_digests()) for (const auto& [name, digest] : digests.value()) line += name + "=" + std::string(digest).substr(0, 12) + " ";
            result.early_digests.push_back(line);
        }
        if (tick == 16 || tick == 20) {
            const auto saved = must(root_owner.game()->save_galactic_ai());
            if (saved.state) result.probe_saves[tick] = std::map<std::string, std::vector<std::uint8_t>>(saved.state->components.begin(), saved.state->components.end());
        }
        const auto& view = observed->runtimes.front();
        if (tick <= 20 && view.write_probe) {
            // Which AI-state writes land outside a window body, per tick (the late body runs later than the cut; the two arms must agree).
            using Writer = eawr::script::foc::GalacticAiWriteProbe::Writer;
            std::cout << "UW_DAY writes tick=" << tick << " engine=" << view.write_probe->outside(Writer::engine)
                << " actions=" << view.write_probe->outside(Writer::actions) << " tracked=" << view.write_probe->outside(Writer::tracked) << std::endl;
        }
        if (const auto actions = view.actions.lock())
            for (const auto& [build, purchase] : actions->purchases()) {
                const auto name = type_names.find(purchase.requested_type);
                build_owners[build] = {purchase.player, name == type_names.end() ? std::string("?") : name->second};
            }
        for (const auto& fleet : state.galaxy->fleets()) fleet_owners[fleet.id] = fleet.owner;
        for (const auto& event : state.galaxy->events()) {
            if (event.kind == gc::GalacticEventKind::production_started || event.kind == gc::GalacticEventKind::production_completed) {
                const auto found = build_owners.find(event.sequence);
                if (found == build_owners.end()) continue;
                ++production[found->second.first][found->second.second][event.kind == gc::GalacticEventKind::production_started ? 0 : 1];
            }
            if (event.kind != gc::GalacticEventKind::movement_begin || !seen_moves.emplace(event.tick, event.subject, event.value).second) continue;
            const auto planet = std::find_if(state.galaxy->planets().begin(), state.galaxy->planets().end(),
                [&](const auto& row) { return row.id == event.value; });
            const auto player = fleet_owners.find(event.subject);
            if (player == fleet_owners.end() || planet == state.galaxy->planets().end()) continue;
            ++moves[player->second];
            if (planet->owner != player->second) { ++hostile[player->second]; if (!first_hostile[player->second]) first_hostile[player->second] = event.tick; }
        }
        if (const auto& economy = state.galaxy->player_economy())
            for (const auto& row : economy->players) {
                peak_credits[row.player] = std::max<std::int64_t>(peak_credits[row.player], row.credits.floor_to_integer());
                final_credits[row.player] = row.credits.floor_to_integer();
                if (tick == 5400) result.counters[names[row.player] + ".credits_at_5400"] = static_cast<std::uint64_t>(std::max<std::int64_t>(final_credits[row.player], 0));
            }
        if (tick == ticks) last_hash = state.state_hash.get();
        if (report && (tick == 1 || tick % (probe ? 300 : 600) == 0 || tick == ticks)) state_report(tick, state.galaxy);
    }
    result.hash = last_hash;
    for (const auto& [player, by_type] : production) for (const auto& [type, counts] : by_type) {
        const auto klass = [&] { for (const auto& [id, name] : type_names) if (name == type) return type_classes[id]; return std::string(); }();
        if (report) std::cout << "UW_DAY production player=" << names[player] << " type=" << type << " class=" << klass
            << " started=" << counts[0] << " completed=" << counts[1] << std::endl;
        result.counters[names[player] + ".started"] += counts[0];
        result.counters[names[player] + ".started." + klass] += counts[0];
        result.counters[names[player] + ".completed"] += counts[1];
    }
    for (const auto& [player, count] : moves) {
        if (report) std::cout << "UW_DAY moves player=" << names[player] << " all=" << count << " hostile=" << hostile[player]
            << " first_hostile=" << first_hostile[player] << " peak_credits=" << peak_credits[player] << std::endl;
        result.counters[names[player] + ".moves"] = count; result.counters[names[player] + ".hostile"] = hostile[player];
    }
    for (const auto& [player, peak] : peak_credits) result.counters[names[player] + ".peak_credits"] = static_cast<std::uint64_t>(std::max<std::int64_t>(peak, 0));
    for (const auto& [player, credits] : final_credits) result.counters[names[player] + ".final_credits"] = static_cast<std::uint64_t>(std::max<std::int64_t>(credits, 0));
    // WGCH-167: successful AI submissions, excluding the startup corruption on
    // owned planets. Counts the ordinary ability host, not plan success labels.
    if (const auto* abilities = root_owner.game()->galaxy().ability_state())
        for (const auto& usage : abilities->corruption_usage) {
            std::uint64_t total{};
            for (const auto uses : usage.uses) total += uses;
            result.counters[names[usage.player] + ".corruptions"] = total;
            if (report) std::cout << "UW_DAY corruption player=" << names[usage.player] << " started=" << total << std::endl;
        }
    if (const auto engine = observed->runtimes.front().engine.lock()) {
        const auto refusals = engine->galactic_refusals();
        result.refusal_rows = refusals.size();
        for (const auto& [key, count] : refusals) {
            result.counters[names[key.first] + ".refusal." + key.second] = count;
            if (key.second.starts_with("budget:")) result.counters[names[key.first] + ".unavailable_budgets"] += count;
        }
    }
    return result;
}
int main_run(int argc, char** argv) {
    std::cout << "CTEST_FULL_OUTPUT" << std::endl;
    if (argc > 1 && std::string_view(argv[1]) == "--equality") {
        // 1/2/4/8 workers must agree on the whole composed state and the same production/move counters.
        const std::uint64_t ticks = argc > 2 ? std::stoull(argv[2]) : 1800;
        std::optional<Result> first;
        // Observer counters stay empty when not requested (gc_profile off): no refusal row at all.
        galactic_campaign_gate::check(run(300, 1, "Sandbox_Equal_Footing_Empire", false, false, false).refusal_rows == 0,
            "refusal counters are empty when observation is off");
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            auto current = run(ticks, workers, "Sandbox_Equal_Footing_Empire", false);
            std::cout << "UW_DAY equality workers=" << workers << " ticks=" << ticks << " hash=" << current.hash << std::endl;
            if (!first) first = std::move(current);
            else {
                galactic_campaign_gate::check(current.hash == first->hash, "composed state hash differs across worker counts");
                galactic_campaign_gate::check(current.counters == first->counters, "production/move/refusal counters differ across worker counts");
            }
        }
        return 0;
    }
    const std::uint64_t ticks = argc > 1 ? std::stoull(argv[1]) : 5400;
    const std::string campaign = argc > 2 ? argv[2] : "Sandbox_Equal_Footing_Empire";
    const bool probe = argc > 4 && std::string_view(argv[4]) == "probe";
    // A late window is cut at its first tick and counts its refusals only when its body runs, on its last tick; an early window counts
    // them at the cut. The counters of the two arms therefore agree only after the last tick of a window, so the run has to end there.
    if (const auto late = galactic_campaign_gate::test_schedule(); late.late_inline)
        galactic_campaign_gate::check(ticks % late.batch_ticks == 0, "a late against early run ends on the last tick of an AI window");
    const auto base = run(ticks, 4, campaign, true, probe);
    std::cout << "UW_DAY final workers=4 ticks=" << ticks << " hash=" << base.hash << std::endl;
    // Async step 3 exit (the M2 gate) on a mod campaign: the late inline schedule against the early inline schedule (the same
    // whole-window adoption), equal on every tick and in every counter.
    if (const auto late = galactic_campaign_gate::test_schedule(); late.late_inline) {
        auto early_schedule = late; early_schedule.late_inline = false;
        const auto early = run(ticks, 4, campaign, false, false, true, early_schedule);
        std::size_t differing{}; std::uint64_t first_difference{};
        for (std::size_t index = 0; index < std::min(early.tick_hashes.size(), base.tick_hashes.size()); ++index)
            if (early.tick_hashes[index] != base.tick_hashes[index] && !differing++) first_difference = index + 1;
        std::cout << "UW_DAY late_vs_early ticks=" << base.tick_hashes.size() << " differing_ticks=" << differing
            << " first_difference=" << first_difference << " counters_equal=" << (early.counters == base.counters) << std::endl;
        auto names = early.counters; names.insert(base.counters.begin(), base.counters.end());
        for (const auto& [name, unused] : names) {
            const auto a = early.counters.find(name), b = base.counters.find(name);
            const auto in_early = a == early.counters.end() ? std::uint64_t{} : a->second, in_late = b == base.counters.end() ? std::uint64_t{} : b->second;
            if (in_early != in_late) std::cout << "UW_DAY late_diff counter=" << name << " early=" << in_early << " late=" << in_late << std::endl;
        }
        if (differing) {
            for (std::size_t index = 0; index < std::min<std::size_t>(64, base.early_digests.size()); ++index)
                if (early.tick_hashes[index] != base.tick_hashes[index])
                    std::cout << "UW_DAY late_diff tick=" << index + 1 << " early: " << early.early_digests[index] << " late: " << base.early_digests[index] << std::endl;
            for (const auto& [tick, late_components] : base.probe_saves) {
                const auto early_found = early.probe_saves.find(tick);
                if (early_found == early.probe_saves.end()) continue;
                for (const auto& [name, bytes] : late_components) {
                    const auto other = early_found->second.find(name);
                    if (other == early_found->second.end()) { std::cout << "UW_DAY late_diff save tick=" << tick << " component=" << name << " only in late" << std::endl; continue; }
                    if (other->second == bytes) continue;
                    const auto mismatch = std::mismatch(bytes.begin(), bytes.end(), other->second.begin(), other->second.end());
                    std::cout << "UW_DAY late_diff save tick=" << tick << " component=" << name << " late_bytes=" << bytes.size() << " early_bytes=" << other->second.size()
                        << " first_offset=" << std::distance(bytes.begin(), mismatch.first) << std::endl;
                    if (name != "galactic-async") continue;
                    // The outbox part of the lane block, slice by slice: which field of which intent differs.
                    auto late_state = eawr::script::foc::galactic_ai::decode_outbox_state(bytes, true);
                    auto early_state = eawr::script::foc::galactic_ai::decode_outbox_state(other->second, true);
                    if (!late_state || !early_state) { std::cout << "UW_DAY late_diff outbox undecodable" << std::endl; continue; }
                    const auto& a = early_state.value(); const auto& b = late_state.value();
                    std::cout << "UW_DAY late_diff outbox early(frontier=" << a.frontier.id << "/" << a.frontier.invasion << " floor=" << a.floor << " slices=" << a.slices.size()
                        << " ai_ticks=" << a.ai_ticks << " tail=" << a.tail.size() << ") late(frontier=" << b.frontier.id << "/" << b.frontier.invasion << " floor=" << b.floor
                        << " slices=" << b.slices.size() << " ai_ticks=" << b.ai_ticks << " tail=" << b.tail.size() << ")" << std::endl;
                    if (a.tail != b.tail) {
                        const auto tail_mismatch = std::mismatch(b.tail.begin(), b.tail.end(), a.tail.begin(), a.tail.end());
                        std::cout << "UW_DAY late_diff tail first_offset=" << std::distance(b.tail.begin(), tail_mismatch.first) << " of " << b.tail.size() << "/" << a.tail.size() << std::endl;
                        // Which block of the tail (inbox, billing view, story globals, stage losses, finished window) the first difference is in.
                        const std::span<const std::uint8_t> tail(b.tail);
                        cp::GalacticAiLaneInbox inbox; cp::GalacticAiBillingView view; cp::GalacticStoryGlobals globals; cp::GalacticAiStageLosses losses;
                        std::size_t at = 0;
                        const auto step = [&](const char* name, auto& block) {
                            const auto used = block.restore_prefix(tail.subspan(at));
                            if (!used) { std::cout << " " << name << "=undecodable"; return false; }
                            at += used.value(); std::cout << " " << name << "_ends=" << at; return true;
                        };
                        {
                            // The bytes around the first difference, as text where printable (strings of a note or a digest show).
                            const auto from = static_cast<std::size_t>(std::distance(b.tail.begin(), tail_mismatch.first));
                            const auto show = [&](const char* label, const std::vector<std::uint8_t>& bytes) {
                                std::cout << "UW_DAY late_diff bytes " << label << " [" << (from > 24 ? from - 24 : 0) << "..]: ";
                                for (std::size_t i = from > 24 ? from - 24 : 0; i < std::min(bytes.size(), from + 120); ++i) {
                                    const auto c = bytes[i];
                                    if (c >= 32 && c < 127) std::cout << static_cast<char>(c); else std::cout << '.';
                                }
                                std::cout << std::endl;
                            };
                            show("early", a.tail); show("late ", b.tail);
                        }
                        std::cout << "UW_DAY late_diff tail blocks";
                        if (step("inbox", inbox) && step("view", view) && step("globals", globals)) step("losses", losses);
                        std::cout << " finished_from=" << at << std::endl;
                    }
                    for (std::size_t i = 0; i < std::min(a.slices.size(), b.slices.size()); ++i) {
                        const auto& x = a.slices[i]; const auto& y = b.slices[i];
                        if (x.snapshot_tick != y.snapshot_tick || x.virtual_tick != y.virtual_tick || x.apply_tick != y.apply_tick || x.intents.size() != y.intents.size() || x.commands.size() != y.commands.size()) {
                            std::cout << "UW_DAY late_diff slice " << i << " header early(s=" << x.snapshot_tick << " j=" << x.virtual_tick << " apply=" << x.apply_tick << " intents=" << x.intents.size() << " commands=" << x.commands.size()
                                << ") late(s=" << y.snapshot_tick << " j=" << y.virtual_tick << " apply=" << y.apply_tick << " intents=" << y.intents.size() << " commands=" << y.commands.size() << ")" << std::endl;
                            break;
                        }
                        bool found = false;
                        for (std::size_t k = 0; k < x.intents.size() && !found; ++k) {
                            const auto& p = x.intents[k]; const auto& q = y.intents[k];
                            if (p.player != q.player || p.record.first_id != q.record.first_id || p.record.next_id != q.record.next_id || p.record.first_invasion != q.record.first_invasion
                                || p.record.next_invasion != q.record.next_invasion || p.record.request.index() != q.record.request.index()) {
                                std::cout << "UW_DAY late_diff slice " << i << " intent " << k << " early(player=" << p.player << " kind=" << p.record.request.index() << " ids=" << p.record.first_id << ".." << p.record.next_id
                                    << " inv=" << p.record.first_invasion << ".." << p.record.next_invasion << ") late(player=" << q.player << " kind=" << q.record.request.index() << " ids=" << q.record.first_id << ".." << q.record.next_id
                                    << " inv=" << q.record.first_invasion << ".." << q.record.next_invasion << ")" << std::endl;
                                found = true;
                            }
                        }
                        if (found) break;
                    }
                }
            }
        }
        galactic_campaign_gate::check(early.tick_hashes.size() == base.tick_hashes.size() && !differing && early.hash == base.hash,
            "late inline equals early inline on every tick of the campaign");
        galactic_campaign_gate::check(early.counters == base.counters, "late inline equals early inline in every production, move and refusal counter");
    }
    // Seed 1, 4 workers, 5400 ticks. Floors from the ORIGINAL game: stock Equal Footing with the Empire as the idle human seat (Underworld
    // and Rebel AI at Medium), debug build with its AI log on, normal speed, game clock 0..180 s; two full runs on two retail hosts
    // (gc-8549 runs C1 and C2, 2026-11-26) agree on every count, so there is no measured spread; per-run values:
    // out/gc/ai-floors-original-1125/table.md. Original by tick 5400: Underworld starts 10 special structures, 3 hero companies and 1
    // starbase (first at tick 2223) and no space unit (its first is at tick 8437); Rebel starts 3 starbases and 13 special structures;
    // the Underworld issues 28 fleet move steps (one move command per adjacent step, as ours does) and holds 1929..3329 credits at 171 s.
    // The earlier "moves >= 100" was half of one of our own builds, not the original.
    const auto count = [&](const std::string& key) { const auto found = base.counters.find(key); return found == base.counters.end() ? std::uint64_t{} : found->second; };
    const bool corruption_run = argc > 3 && std::string_view(argv[3]) == "corruption";
    if (corruption_run)
        galactic_test::expect(count("Underworld.corruptions") > 0, "AI corruption plan starts corruption in the ordinary stock campaign");
    if (campaign == "Sandbox_Equal_Footing_Empire") {
        galactic_test::expect(count("Underworld.unavailable_budgets") == 0, "no Underworld budget equation ends unavailable");
        galactic_test::expect(count("Underworld.started.SpecialStructure") >= 4, "Underworld starts structures it authored");
        // The original's floor holds for the first 5400 ticks, and the 5400 tick run checks it there (#8549). The long run used to pass on
        // one late starbase; since the Underworld is paid for kills in racketeering systems (WAR-127) it spends that money elsewhere.
        if (corruption_run) std::cout << "UW_DAY observation Underworld.started.StarBase=" << count("Underworld.started.StarBase") << std::endl;
        else galactic_test::expect(count("Underworld.started.StarBase") >= 1, "Underworld starts a starbase");
        galactic_test::expect(count("Underworld.started.HeroCompany") >= 2, "Underworld buys saboteur teams for its deployment plan");
        // Observation only: the original starts its first Underworld space unit at tick 8437, after this window, so none here is not a fault.
        std::cout << "UW_DAY observation Underworld.started.SpaceUnit=" << count("Underworld.started.SpaceUnit") << std::endl;
        // The balance floor is the original's at tick 5400, so the long corruption run reads it there: its end balance is
        // whatever the campaign holds when a pending battle stops it.
        if (corruption_run) std::cout << "UW_DAY observation Underworld.final_credits=" << count("Underworld.final_credits")
            << " credits_at_5400=" << count("Underworld.credits_at_5400") << std::endl;
        galactic_test::expect(count(corruption_run ? "Underworld.credits_at_5400" : "Underworld.final_credits") < 4000,
            "Underworld spends its credits instead of hoarding them");
        galactic_test::expect(count("Underworld.moves") >= 25, "Underworld keeps moving fleets (original 28 steps by tick 5400, floor 10 % below)");
        galactic_test::expect(count("Rebel.started.StarBase") >= 2 && count("Rebel.started.SpecialStructure") >= 8, "Rebel keeps building");
    }
    // "observe": deliberately nonzero so ctest prints the counters of a passing run (observation only).
    if (argc > 3 && std::string_view(argv[3]) == "observe") return 1;
    return galactic_test::failures == 0 ? 0 : 1;
}
} // namespace
int case_galactic_ai_underworld_day_tests(int argc, char** argv) {
    try { return main_run(argc, argv); }
    catch (const MissingWorkshopMod& error) { std::cout << "SKIPPED: " << error.what() << std::endl; return 77; }
    catch (const std::exception& error) { std::cerr << error.what() << std::endl; return 1; }
}
