// #10153 (CGS-28/30): the installed Equal Footing campaign with the native AI. New campaigns draw different seeds; a save
// keeps its seed through every load route (the same campaign, another run of it, the menu's fresh preparation) and
// continues exactly like the run that never loaded. A seed-0 save (every single-player campaign started before the draw)
// does the same. Every route is taken twice: strict (the exact saved state) and as the viewer loads (player_load, whose
// post-load fixup changes the session hash, never the seed, fleets, credits or planets). The recording keeps the seed and
// replays from tick zero to the saved hash, without and with the native AI (#10250; a development oracle, never a load
// route), at 1, 2, 4 and 8 workers.
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../../apps/viewer/src/galactic/campaign_seed.hpp"
#include "../../src/platform/galactic/save_repository.hpp"
#include "eawr/checkpoint/checkpoint.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/net/galactic_lobby.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace platform = eawr::platform;
namespace cp = eawr::campaign;
namespace ck = eawr::checkpoint;
namespace gc = eawr::sim::galactic;
using namespace std::chrono_literals;
using eawr::testing::result_diagnostic::take;

int failures{};
void expect(const bool condition, const std::string& message) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}

constexpr std::uint64_t save_tick = 600;
constexpr std::uint64_t end_tick = 1200;
const std::string campaign_name = "Sandbox_Equal_Footing_Underworld";

// The installed campaign as the viewer lays it out: every faction a seat, one human, the rest AI.
struct Installed {
    std::shared_ptr<const eawr::vfs::Vfs> files;
    eawr::data::LoadResult loaded;
    eawr::data::galactic::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::CampaignSetupOptions setup;
    gc::SeatId human{};

    static std::shared_ptr<const eawr::vfs::Vfs> mount(const std::filesystem::path& game) {
        std::vector<eawr::vfs::MountSpec> mounts;
        for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
            mounts.push_back(take(eawr::vfs::resolve_manifest_mount(id, game / folder / "Data")).mount);
        return std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    }
    explicit Installed(const std::filesystem::path& game)
        : files(mount(game)), loaded(take(eawr::data::load_catalog(*files, eawr::data::Profile::foc))),
          data(take(eawr::data::galactic::load_galactic_data(*files, loaded.catalog))),
          types(eawr::units::galactic_type_table(loaded.catalog)) {
        const auto* source = data.campaign(campaign_name);
        if (!source) throw std::runtime_error("installed campaign missing: " + campaign_name);
        for (const auto& faction : data.factions) {
            const auto id = static_cast<gc::PlayerId>(setup.players.size() + 1);
            const bool local = faction.name == source->starting_active_player;
            setup.players.push_back({{id, id, 0}, faction.name, true});
            setup.seats.push_back({gc::SeatId{id}, id, local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
            if (local) { setup.solo_reference_human = id; human = {id}; }
        }
        std::vector<std::string> originals;
        for (const auto& type : types.types) originals.push_back(type.name);
        std::sort(originals.begin(), originals.end());
        for (const auto& name : originals) setup.types.push_back({setup.types.size() + 1, name});
    }
    [[nodiscard]] std::unique_ptr<platform::PreparedLiveCampaign> prepare(const std::uint64_t seed, const bool native_ai = true) const {
        auto options = setup;
        options.seed = seed;
        return take(platform::PreparedLiveCampaign::create(files, loaded.catalog, data, types, campaign_name, options,
            "Normal_Default", native_ai));
    }
};

platform::LiveGameSession::Options live_options(const std::size_t workers, const std::string& directory) {
    platform::LiveGameSession::Options options;
    options.workers = workers;
    options.pacing = platform::LiveGameSession::Pacing::driven;
    options.saves.directory = directory;
    return options;
}

void advance(platform::LiveGameSession& live, const std::uint64_t tick) {
    eawr::sim::EntityId answered{};
    if (!platform::advance_unattended(live, tick, std::chrono::minutes(10), answered).reached)
        throw std::runtime_error("campaign did not reach tick " + std::to_string(tick));
}

// A campaign that saves at save_tick and keeps running without ever loading.
struct Uninterrupted {
    std::string name;
    std::uint64_t seed{};
    std::uint64_t barrier{};
    std::string saved_hash;
    std::vector<gc::Fleet> fleets; // what the player compares, at the barrier
    std::vector<gc::GalacticPlayerEconomy> economy;
    std::vector<gc::Planet> planets;
    std::vector<std::string> after; // per-tick hashes from the barrier to end_tick
    mutable std::vector<std::string> player_after; // the same after a player load: one game on every route
    std::shared_ptr<const platform::CampaignServiceConfiguration> services;
    std::unique_ptr<platform::LiveGameSession> live;
};

Uninterrupted run(const Installed& installed, const std::string& directory, const std::string& name, const std::uint64_t seed,
    const bool native_ai = true) {
    Uninterrupted out;
    out.name = name;
    out.seed = seed;
    auto prepared = installed.prepare(seed, native_ai);
    expect(prepared->native_ai_installed() == native_ai, name + ": the native AI is installed as asked");
    expect(prepared->layout().seed == seed, name + ": the prepared campaign holds the chosen seed");
    out.services = prepared->services();
    out.live = take(platform::LiveGameSession::start(std::move(prepared), live_options(4, directory)));
    advance(*out.live, save_tick);
    platform::LiveSaveRequest request;
    request.seat = installed.human;
    request.name = name;
    const auto token = out.live->request_save(request);
    advance(*out.live, save_tick + 1);
    if (!out.live->wait_save(token, std::chrono::minutes(5))) throw std::runtime_error("save did not finish: " + name);
    const auto outcome = out.live->terminal_save_outcome(token);
    if (!outcome || outcome->phase != platform::LiveSavePhase::completed) throw std::runtime_error("save failed: " + name);
    out.barrier = out.live->completed_tick();
    out.saved_hash = out.live->tick_hashes().back();
    const auto at_save = out.live->frame().latest;
    if (!at_save || !at_save->player_economy()) throw std::runtime_error("no snapshot at the save: " + name);
    out.fleets.assign(at_save->fleets().begin(), at_save->fleets().end());
    out.economy.assign(at_save->player_economy()->players.begin(), at_save->player_economy()->players.end());
    out.planets.assign(at_save->planets().begin(), at_save->planets().end());
    advance(*out.live, end_tick);
    const auto hashes = out.live->tick_hashes();
    out.after.assign(hashes.begin() + static_cast<std::ptrdiff_t>(out.barrier), hashes.end());
    return out;
}

void load_and_continue(platform::LiveGameSession& owner, const Uninterrupted& source, const std::size_t workers,
    const std::string& directory, const std::string& route) {
    const auto label = source.name + " " + route + " workers=" + std::to_string(workers);
    auto loaded = take(owner.prepare_load(source.name, false));
    expect(loaded->completed_tick() == source.barrier && loaded->state_sha256() == source.saved_hash, label + ": exact saved state");
    expect(loaded->layout().seed == source.seed, label + ": the saved seed, with no redraw");
    auto restored = take(platform::LiveGameSession::start(std::move(loaded), live_options(workers, directory)));
    advance(*restored, end_tick);
    expect(restored->tick_hashes() == source.after, label + ": every tick equals the run that never loaded");
    expect(restored->record().setup.seed == source.seed, label + ": the continued recording carries the seed");
    restored->stop();
    std::cout << "PASS-CHECKED " << label << " seed=" << source.seed << std::endl;
}

// The viewer's own route: prepare_load's default, player_load.
void player_load_and_continue(platform::LiveGameSession& owner, const Uninterrupted& source, const std::size_t workers,
    const std::string& directory, const std::string& route) {
    const auto label = source.name + " " + route + " player load workers=" + std::to_string(workers);
    auto loaded = take(owner.prepare_load(source.name));
    expect(loaded->completed_tick() == source.barrier, label + ": the saved tick");
    expect(loaded->layout().seed == source.seed, label + ": the saved seed, with no redraw");
    auto restored = take(platform::LiveGameSession::start(std::move(loaded), live_options(workers, directory)));
    const auto snapshot = restored->frame().latest;
    expect(snapshot && snapshot->player_economy() && std::ranges::equal(snapshot->fleets(), source.fleets)
            && std::ranges::equal(snapshot->player_economy()->players, source.economy)
            && std::ranges::equal(snapshot->planets(), source.planets),
        label + ": the fleets, credits and planets of the save");
    advance(*restored, end_tick);
    if (source.player_after.empty()) source.player_after = restored->tick_hashes();
    else expect(restored->tick_hashes() == source.player_after, label + ": every tick equals the other player loads");
    expect(restored->record().setup.seed == source.seed, label + ": the continued recording carries the seed");
    restored->stop();
    std::cout << "PASS-CHECKED " << label << " seed=" << source.seed << std::endl;
}

// The save's recording carries the seed; replaying it from tick zero: "equal", "differs" or why it stopped.
std::string full_replay(const std::string& directory, const Uninterrupted& source, const std::size_t workers) {
    const auto bytes = take(platform::save_detail::read(directory, source.name));
    const platform::ThreadWorkerAdapter pool(workers);
    const auto replayed = ck::replay_game_checkpoint_for_testing(bytes, ck::game_identities(source.live->record().setup),
        source.services->restore, pool);
    std::string outcome;
    if (!replayed) outcome = replayed.error().message;
    else if (replayed.value().session.galaxy().setup().seed != source.seed) outcome = "replayed another seed";
    else outcome = replayed.value().session.state_sha256() == source.saved_hash ? "equal" : "differs";
    std::cout << "REPLAY " << source.name << " seed=" << source.seed << " workers=" << workers << ": " << outcome << std::endl;
    return outcome;
}

void check(const Installed& installed, const std::string& directory, const Uninterrupted& source, const std::uint64_t other_seed) {
    const auto bytes = take(platform::save_detail::read(directory, source.name));
    const auto saved = take(ck::parse_checkpoint(bytes));
    expect(saved.header.seed == source.seed, source.name + ": the save header holds the seed");
    const auto slot = take(platform::read_save_slot(directory, source.name));
    expect(slot.seed == source.seed && slot.campaign.has_value(), source.name + ": the save slot publishes the seed");
    const auto identities = ck::game_identities(source.live->record().setup);
    const platform::ThreadWorkerAdapter pool(2);
    // The same campaign loads its own save.
    load_and_continue(*source.live, source, 1, directory, "same campaign");
    player_load_and_continue(*source.live, source, 1, directory, "same campaign");
    // Another run of the campaign loads it (a quick load or load list after starting a new campaign).
    auto other = installed.prepare(other_seed);
    const auto other_services = other->services();
    expect(!ck::load_game_checkpoint(bytes, identities, other_services->restore, pool),
        source.name + ": services prepared for another seed cannot restore it by themselves");
    auto running = take(platform::LiveGameSession::start(std::move(other), live_options(4, directory)));
    load_and_continue(*running, source, 8, directory, "another run");
    player_load_and_continue(*running, source, 8, directory, "another run");
    running->stop();
    // The menu: the slot's seed prepares the campaign, then the save loads into it.
    auto fresh = take(platform::LiveGameSession::start(installed.prepare(slot.seed), live_options(4, directory)));
    load_and_continue(*fresh, source, 4, directory, "menu");
    player_load_and_continue(*fresh, source, 4, directory, "menu");
    fresh->stop();
}
} // namespace

int main() {
    try {
        const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        if (!root) { std::cout << "SKIPPED: the campaign seed test requires EAWR_EAW_GAME_ROOT\n"; return 77; }
        const std::string directory = "campaign-seed-stock-saves"; // under the test working directory
        std::filesystem::remove_all(directory);
        const Installed installed{std::filesystem::path(*root)};
        const auto draw = [] {
            return eawr::viewer::galactic::local_campaign_seed({}, [] { return eawr::net::draw_galactic_session_seed(); });
        };
        const auto first = draw(), second = draw();
        expect(first != second, "two new campaigns get different seeds");
        const auto drawn = run(installed, directory, "drawn-seed", first);
        const auto old = run(installed, directory, "seed-zero", 0);
        expect(drawn.saved_hash != old.saved_hash, "campaigns with different seeds are different games");
        check(installed, directory, drawn, second);
        check(installed, directory, old, second);
        for (const std::size_t workers : {1U, 2U, 4U, 8U})
            for (const auto* source : {&drawn, &old})
                expect(full_replay(directory, *source, workers) == "equal", source->name
                    + ": the native campaign's full replay reaches the saved hash at " + std::to_string(workers) + " workers");
        drawn.live->stop();
        old.live->stop();
        // #14015: AI fleet changes can coincide with a history sample. Check
        // recordings that exposed the ordering error and one unaffected seed.
        for (const auto seed : {467676725U, 2211773504U, 2611486533U}) {
            const auto fixed = run(installed, directory, "history-" + std::to_string(seed), seed);
            for (const std::size_t workers : {1U, 2U, 4U, 8U})
                expect(full_replay(directory, fixed, workers) == "equal", fixed.name
                    + ": the history sample matches the live save at " + std::to_string(workers) + " workers");
            fixed.live->stop();
        }
        for (const auto& [name, seed] : {std::pair<std::string, std::uint64_t>{"drawn-seed-no-ai", first}, {"seed-zero-no-ai", 0}}) {
            const auto plain = run(installed, directory, name, seed, false);
            expect(full_replay(directory, plain, 2) == "equal", name + ": the recording replays to the saved hash with its seed");
            plain.live->stop();
        }
        if (failures) { std::cerr << failures << " failures\n"; return 1; }
        std::cout << "campaign seed stock: all checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
