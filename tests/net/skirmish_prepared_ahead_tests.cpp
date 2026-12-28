// A single-player skirmish's first load stages prepared ahead of Start (apps/viewer/src/skirmish_early_prepare.hpp), on a
// mount whose scene (the menu's battle) has finished a tactical load, against the Start path on the same mount (installed
// data; skips without a root). The early path decodes into its own model store with the read-ahead; Start decodes into the
// mount's store inside its load window. Both bound their store with the same budget. Both must give the same start (identity digest), the same unit tables (content
// identity), the same session content and the same load notes; the early path must leave the mount's model cache as it was,
// and a cancelled one must stop.
#include "skirmish_prepare.hpp"
#include "../support/env.hpp"

#include "eawr/core/load_note.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/net/setup.hpp"
#include "eawr/scene/model_prefetch.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace viewer = eawr::presentation::godot_backend;
namespace skirmish = eawr::skirmish;

namespace {
int failures = 0;
void expect(const bool condition, const std::string& what) {
    if (!condition) { std::cerr << "FAIL: " << what << '\n'; ++failures; }
}

std::string text(const eawr::core::LoadNote& note) {
    return note.code + " | " + note.file + " | " + note.object + " | " + note.tag + " | " + note.effective_value + " | "
        + note.message;
}

// What stage 3 builds from a prepared start, reduced to what the comparison reads.
struct Built final {
    std::array<std::uint8_t, 32> tables{};
    std::array<std::uint8_t, 32> start{};
    std::size_t units{};
    std::vector<std::string> notes;
    std::vector<std::string> skipped;
    std::size_t content_units{};
    skirmish::MapBoundsBits map_bounds; // read from the map by the stage, not part of the request
    std::vector<std::uint8_t> offer; // the LAN lobby's setup offer, from the prepared start
};

std::optional<Built> build(const skirmish::Fixture& fixture, eawr::core::Result<viewer::PreparedSkirmish> prepared,
                           const std::string& label) {
    expect(static_cast<bool>(prepared), label + ": prepares");
    if (!prepared) return std::nullopt;
    auto& value = prepared.value();
    std::vector<eawr::sim::tactical::PlayerId> humans;
    for (const auto& player : value.start.players) if (player.lobby && player.human) humans.push_back(player.player.player_id);
    std::vector<eawr::core::Diagnostic> skipped;
    auto content = skirmish::session_content(value.tables, humans, {}, eawr::units::ContentErrors::skip_object, &skipped);
    expect(static_cast<bool>(content), label + ": the session content builds");
    if (!content) return std::nullopt;
    Built built;
    built.tables = eawr::units::content_identity(value.tables);
    built.start = value.start.identity.sha256;
    built.units = value.tables.units.size();
    built.map_bounds = value.inputs.map_bounds;
    auto offer = eawr::net::encode_skirmish_setup(viewer::lan_recording_setup(fixture, value.start));
    expect(static_cast<bool>(offer), label + ": the LAN offer encodes");
    if (offer) built.offer = std::move(offer).value();
    for (const auto& note : value.start.load_notes) built.notes.push_back("start: " + text(note));
    for (const auto& note : content.value().load_notes) built.notes.push_back("content: " + text(note));
    for (const auto& note : value.inputs.placement_load_notes) built.notes.push_back("inputs: " + text(note));
    for (const auto& item : skipped) built.skipped.push_back(eawr::core::format_diagnostic(item));
    built.content_units = content.value().combat.profiles.size();
    return built;
}

void check_case(const std::string& label, const skirmish::Fixture& fixture, const std::shared_ptr<const eawr::vfs::Vfs>& vfs,
                const eawr::data::Catalog& catalog, const std::uint64_t budget, const bool model_facts = true) {
    const auto say = [&](const std::string& what) { return label + ": " + what; };
    // The state a shown battle leaves on the mount: a finished tactical load with a finite model budget.
    eawr::scene::VfsAssetCache scene_cache(*vfs);
    scene_cache.begin_model_load(eawr::scene::default_model_cache_budget_bytes);
    scene_cache.end_model_load(eawr::scene::default_model_cache_budget_bytes);
    const auto before = scene_cache.model_stats();

    const auto early_run = [&](const std::atomic<bool>& cancel) {
        const auto store = eawr::scene::VfsAssetCache::make_private_store();
        eawr::scene::VfsAssetCache bounded(*vfs, store);
        bounded.begin_model_load(budget);
        eawr::scene::ModelPrefetchOptions options;
        options.store = store;
        eawr::scene::ModelPrefetch prefetch(*vfs, options);
        auto result = viewer::prepare_skirmish(fixture, *vfs, catalog, model_facts, &prefetch, &cancel, store);
        prefetch.finish();
        const auto kept = bounded.model_stats();
        expect(kept.cache_budget_bytes == budget && kept.cache_retained_bytes <= budget,
            say("the preparation's store keeps within its budget"));
        return result;
    };
    const std::atomic<bool> stopped{true};
    expect(!early_run(stopped), say("a cancelled early preparation produces nothing"));
    const std::atomic<bool> running{false};
    const auto early = build(fixture, early_run(running), say("early"));
    const auto after = scene_cache.model_stats();
    expect(after.cache_budget_bytes == before.cache_budget_bytes && after.cache_retained_bytes == before.cache_retained_bytes
            && after.unique_loads == before.unique_loads && after.calls == before.calls,
        say("the early preparation leaves the mount's model cache alone"));

    // Start: the battle's load window on the mount's store, the stage without read-ahead.
    scene_cache.begin_model_load(budget);
    const auto start = build(fixture, viewer::prepare_skirmish(fixture, *vfs, catalog, model_facts), say("start"));
    scene_cache.end_model_load(eawr::scene::default_model_cache_budget_bytes);
    if (!early || !start) return;
    expect(early->start == start->start, say("the same start identity digest"));
    expect(early->tables == start->tables, say("the same unit tables content identity"));
    expect(early->units == start->units && early->content_units == start->content_units, say("the same unit counts"));
    expect(early->map_bounds.map_box == start->map_bounds.map_box
            && early->map_bounds.camera_box == start->map_bounds.camera_box, say("the same map and camera bounds"));
    expect(early->offer == start->offer, say("the same LAN setup offer bytes"));
    expect(early->notes == start->notes, say("the same load notes"));
    expect(early->skipped == start->skipped, say("the same skipped types"));
    std::cout << label << ": units " << start->units << ", notes " << start->notes.size() << ", skipped "
              << start->skipped.size() << '\n';
}
} // namespace

int main() {
    const auto root = eawr::testing::environment("EAWR_EAW_GAME_ROOT");
    if (!root || !std::filesystem::is_directory(*root)) {
        std::cout << "SKIPPED: set EAWR_EAW_GAME_ROOT\n";
        return 77;
    }
    try {
        std::vector<eawr::vfs::MountSpec> specs;
        for (const auto& [id, folder] : {std::pair{std::string("expansion"), std::string("corruption")},
                                         std::pair{std::string("base"), std::string("GameData")}}) {
            auto manifest = eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data");
            expect(static_cast<bool>(manifest), "the installed layers mount");
            if (!manifest) return 1;
            specs.push_back(std::move(manifest).value().mount);
        }
        auto mounted = eawr::vfs::Vfs::mount(specs);
        expect(static_cast<bool>(mounted), "the installed vfs mounts");
        if (!mounted) return 1;
        auto vfs = std::make_shared<const eawr::vfs::Vfs>(std::move(mounted).value());
        auto loaded = eawr::data::load_catalog(*vfs, eawr::data::Profile::foc);
        expect(static_cast<bool>(loaded), "the installed catalog loads");
        if (!loaded) return 1;
        const auto& catalog = loaded.value().catalog;

        // 1. The pinned start (default closure only).
        // The budget of an 8 GB machine, and one small enough to evict during the tables.
        constexpr std::uint64_t floor_budget = 256ULL << 20U;
        check_case("pinned start", skirmish::m2_fixture(), vfs, catalog, floor_budget);
        check_case("pinned start, small budget", skirmish::m2_fixture(), vfs, catalog, 1ULL << 20U);
        // A LAN/online battle neither reads nor writes the model facts store.
        check_case("multiplayer start", skirmish::m2_fixture(), vfs, catalog, floor_budget, false);

        // 2. A start whose fleets need types outside the default closure: the second (extended) table load runs on both paths.
        auto base = viewer::prepare_skirmish(skirmish::m2_fixture(), *vfs, catalog, true);
        expect(static_cast<bool>(base), "the pinned start prepares for the extended case");
        if (!base) return 1;
        auto extended = skirmish::m2_fixture();
        std::size_t added = 0;
        for (const char* candidate : {"Victory_Destroyer", "Imperial_Star_Destroyer", "Venator_Class_Star_Destroyer",
                 "Mon_Calamari_Cruiser", "Assault_Frigate", "Broadside_Class_Cruiser", "Corellian_Gunship"}) {
            if (added == 2) break;
            if (base.value().tables.find(candidate)) continue;
            extended.slots.back().fleet.emplace_back(candidate);
            ++added;
        }
        expect(added > 0, "the extended case found a fleet type outside the default closure");
        if (added == 0) return 1;
        check_case("extended start", extended, vfs, catalog, floor_budget);

        // 3. Both table loads of that start share one scan of the mounted scripts, and end in the tables a load that scans for
        // itself gives.
        namespace profile = eawr::core::load_profile;
        profile::Recording recording;
        profile::active = &recording;
        auto shared = viewer::prepare_skirmish(extended, *vfs, catalog, true);
        profile::active = nullptr;
        const auto calls = [&](const profile::Phase phase) { return recording.costs[static_cast<std::size_t>(phase)].calls; };
        expect(calls(profile::Phase::unit_tables) == 2, "the extended start loads the unit tables twice");
        expect(calls(profile::Phase::script_type_scan) == 1, "both table loads share one script scan");
        expect(static_cast<bool>(shared), "the extended start prepares with the shared scan");
        if (!shared) return 1;
        const auto missing = viewer::missing_start_types(extended, base.value().inputs, base.value().tables);
        expect(!missing.empty(), "the extended start needs types outside the default closure");
        std::string failure;
        const auto own_scan = viewer::load_start_tables(*vfs, catalog, failure, extended.map, true, missing);
        expect(own_scan.has_value(), "the tables load with the loader's own scan: " + failure);
        if (!own_scan) return 1;
        expect(eawr::units::content_identity(*own_scan) == eawr::units::content_identity(shared.value().tables),
            "the shared scan gives the same unit tables");
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    return failures == 0 ? 0 : 1;
}
