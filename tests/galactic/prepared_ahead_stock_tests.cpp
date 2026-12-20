// The installed Equal Footing campaign prepared ahead of Start on a mount whose scene (the menu's battle) has finished a
// tactical load, against the Start path on the same mount: the same state digest and the same load notes, and the early
// preparation leaves the mount's model cache as it was.
#include "../support/env.hpp"
#include "../support/result.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/agreed_campaign.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/units/galactic_types.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace platform = eawr::platform;
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
using eawr::testing::result_diagnostic::take;

int failures{};
void expect(const bool condition, const std::string& message) {
    if (!condition) { ++failures; std::cerr << "FAIL: " << message << '\n'; }
}

const std::string campaign_name = "Sandbox_Equal_Footing_Underworld";

std::vector<std::string> notes(const platform::PreparedLiveCampaign& campaign) {
    std::vector<std::string> out;
    for (const auto& note : platform::AgreedCampaignAccess::load_notes(campaign))
        out.push_back(note.code + " | " + note.message + " | " + note.effective_value);
    return out;
}

void run(const std::filesystem::path& game) {
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(take(eawr::vfs::resolve_manifest_mount(id, game / folder / "Data")).mount);
    const auto files = std::make_shared<const eawr::vfs::Vfs>(take(eawr::vfs::Vfs::mount(mounts)));
    const auto loaded = take(eawr::data::load_catalog(*files, eawr::data::Profile::foc));
    const auto data = take(eawr::data::galactic::load_galactic_data(*files, loaded.catalog));
    const auto types = eawr::units::galactic_type_table(loaded.catalog);
    cp::CampaignSetupOptions setup;
    const auto* source = data.campaign(campaign_name);
    if (!source) throw std::runtime_error("installed campaign missing: " + campaign_name);
    for (const auto& faction : data.factions) {
        const auto id = static_cast<gc::PlayerId>(setup.players.size() + 1);
        const bool local = faction.name == source->starting_active_player;
        setup.players.push_back({{id, id, 0}, faction.name, true});
        setup.seats.push_back({gc::SeatId{id}, id, local ? gc::SeatKind::human : gc::SeatKind::ai, id - 1, true, local ? id : 0});
        if (local) setup.solo_reference_human = id;
    }
    std::vector<std::string> names;
    for (const auto& type : types.types) names.push_back(type.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) setup.types.push_back({setup.types.size() + 1, name});
    setup.seed = 7;

    const auto prepare = [&](const cp::PreparationAhead* ahead) {
        return platform::PreparedLiveCampaign::create(files, loaded.catalog, data, types, campaign_name, setup,
            "Normal_Default", true, {300, 1, 3, 3, 300, 1}, false, nullptr, ahead);
    };

    // The state a shown battle leaves on the mount: a finished tactical load with a finite model budget.
    eawr::scene::VfsAssetCache scene_cache(*files);
    scene_cache.begin_model_load(eawr::scene::default_model_cache_budget_bytes);
    scene_cache.end_model_load(eawr::scene::default_model_cache_budget_bytes);
    const auto before = scene_cache.model_stats();

    std::atomic<bool> cancelled{true};
    const cp::PreparationAhead stopped{&cancelled};
    expect(!prepare(&stopped), "a cancelled preparation produces nothing");

    cancelled.store(false);
    const cp::PreparationAhead running{&cancelled};
    const auto early = take(prepare(&running));
    const auto after = scene_cache.model_stats();
    expect(after.cache_budget_bytes == before.cache_budget_bytes && after.cache_retained_bytes == before.cache_retained_bytes
            && after.unique_loads == before.unique_loads,
        "the early preparation leaves the mount's model cache alone");

    scene_cache.begin_galactic_preparation(); // what Start does before it prepares
    const auto start = take(prepare(nullptr));
    expect(early->state_sha256() == start->state_sha256(), "the same start state");
    expect(notes(*early) == notes(*start), "the same load notes");
    for (const auto& note : notes(*early)) std::cout << "early note: " << note << '\n';
    for (const auto& note : notes(*start)) std::cout << "start note: " << note << '\n';
}
} // namespace

int main() {
    try {
        const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
        if (!root) { std::cout << "SKIPPED: the prepared-ahead test requires EAWR_EAW_GAME_ROOT\n"; return 77; }
        run(std::filesystem::path(*root));
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
