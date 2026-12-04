// P2-04 (#67) tick-zero contracts. The synthetic placements, factions and unit
// tables are invented here. The committed m2-start replay is checked without
// the game: its header and setup alone give the pinned tick-zero hash. With
// EAWR_EAW_GAME_ROOT set, the pinned FoC fixture is also built read-only from
// the installation and must reproduce that replay byte for byte; nothing from
// the installation is written.

#include "../support/env.hpp"
#include "../support/check.hpp"
#include "../support/temp_dir.hpp"
#include "skirmish_start_support.hpp"
#include "eawr/skirmish/placement.hpp"
#include "eawr/skirmish/start.hpp"
#include "eawr/skirmish/setup.hpp"
#include "eawr/skirmish/roster_gate.hpp"
#include "eawr/skirmish/ai.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/scene/scene.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/sim/tactical/session.hpp"
#include "eawr/units/unit_tables.hpp"
#include "eawr/vfs/vfs.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace skirmish_start_test_support {


// The tick-zero state hash of the committed m2-start replay (FoC data, fixture seed 67).
constexpr std::string_view m2_tick_zero_state = "99748629f945fe86401c714cfce594d7dc6a39fc4a3abbf2607af68c442716f8";
// docs/unit-data.md: the FoC fleet's unit-table identity, the replay's content identity.
constexpr std::string_view m2_content_identity = "cd4ea020e8d2655ea64a488252a3609e41b1cfd07b572fcc991a88ed83c8625d";

eawr::testing::Checker local_checker;
int& failures = local_checker.failures;

void expect(const bool condition, const std::string_view message) {
    if (!condition) local_checker.check_before_print(condition, message, std::cerr, "FAIL: ");
}

std::optional<std::string> environment(const char* name) {
    return eawr::testing::environment(name);
}

Fixed whole(const std::int64_t value) { return Fixed::from_raw(value * Fixed::scale); }

Vec3 at(const std::int64_t x, const std::int64_t y) { return {whole(x), whole(y), Fixed{}}; }

std::string hex(const std::array<std::uint8_t, 32>& bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string text;
    for (const auto byte : bytes) {
        text.push_back(digits[byte >> 4U]);
        text.push_back(digits[byte & 15U]);
    }
    return text;
}

bool near(const Fixed value, const std::int64_t raw, const std::int64_t quanta) {
    const auto difference = value.raw() - raw;
    return difference >= -quanta && difference <= quanta;
}

skirmish::MapPlacement marker(const std::uint32_t record, std::string type, const Vec3 position, const std::int64_t yaw) {
    skirmish::MapPlacement placement;
    placement.record = record;
    placement.type = std::move(type);
    placement.element = "Marker";
    placement.owner_index = 3;
    placement.owner_faction = "Neutral";
    placement.position = position;
    placement.orientation_degrees = Vec3{Fixed{}, Fixed{}, whole(yaw)};
    placement.marker = true;
    return placement;
}

skirmish::MapPlacement object(const std::uint32_t record, std::string type, std::string element,
    const std::int32_t owner, std::string faction, const Vec3 position, const std::int64_t yaw) {
    skirmish::MapPlacement placement;
    placement.record = record;
    placement.type = std::move(type);
    placement.element = std::move(element);
    placement.owner_index = owner;
    placement.owner_faction = std::move(faction);
    placement.position = position;
    placement.orientation_degrees = Vec3{Fixed{}, Fixed{}, whole(yaw)};
    placement.hull = whole(20);
    return placement;
}

eawr::units::UnitType unit_type(std::string id, const UnitKind kind, std::string affiliation,
    const std::optional<std::int64_t> power) {
    eawr::units::UnitType type;
    type.id = std::move(id);
    type.kind = kind;
    type.living_projectile_collision = kind != UnitKind::squadron;
    type.affiliation = std::move(affiliation);
    if (power) type.ai_combat_power = whole(*power);
    return type;
}

std::optional<std::vector<std::uint8_t>> read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

void identity_sound_names() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("eawr-sfx-identity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto write = [](const fs::path& path, const std::string_view text) {
        fs::create_directories(path.parent_path());
        std::ofstream out(path, std::ios::binary); out << text;
    };
    write(root / "base/XML/SFXEventFiles.xml", "<SFXEvent_Files><File>base.xml</File></SFXEvent_Files>");
    write(root / "base/XML/SFXEventFilesAdditions.xml", "<SFXEvent_Files><File>lower.xml</File></SFXEvent_Files>");
    write(root / "base/XML/base.xml", "<Events><SFXEvent Name='Stock_Event'/></Events>");
    write(root / "base/XML/lower.xml", "<Events><SFXEvent Name='Lower_Event'/></Events>");
    write(root / "revised/XML/SFXEventFilesAdditions.xml", "<SFXEvent_Files><File>revised.xml</File></SFXEvent_Files>");
    write(root / "revised/XML/revised.xml", "<Events><SFXEvent Name='Revised_Only'/></Events>");
    const std::array mounts{eawr::vfs::MountSpec{std::string(eawr::vfs::revised_layer_id), root / "revised", "data", {}},
        eawr::vfs::MountSpec{"base", root / "base", "data", {}}};
    auto files = eawr::vfs::Vfs::mount(mounts);
    expect(bool(files), "sound identity fixture mounts");
    if (files) {
        const auto names = skirmish::identity_sfx_event_names(files.value());
        expect(names.contains("STOCK_EVENT") && names.contains("LOWER_EVENT") && !names.contains("REVISED_ONLY"),
            "sound identity uses the matched lower registry and excludes Revised-only events");
    }
    eawr::testing::remove_temp_directory(root);

    // Two peers share the lower registry (which includes a Revised presentation file) and its lower copy without event X.
    // Only peer A has a Revised layer that adds X to that file: both must get the same name set, so the same TL-05 decision.
    const auto peer_root = fs::temp_directory_path() / ("eawr-sfx-identity-peers-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    write(peer_root / "base/XML/SFXEventFiles.xml", "<SFXEvent_Files><File>RevisedGiftSFX.xml</File></SFXEvent_Files>");
    write(peer_root / "base/XML/revisedgiftsfx.xml", "<Events><SFXEvent Name='Shared_Event'/></Events>");
    write(peer_root / "revised/XML/RevisedGiftSFX.xml", "<Events><SFXEvent Name='Shared_Event'/><SFXEvent Name='Event_X'/></Events>");
    const std::array peer_a_mounts{eawr::vfs::MountSpec{std::string(eawr::vfs::revised_layer_id), peer_root / "revised", "data", {}},
        eawr::vfs::MountSpec{"base", peer_root / "base", "data", {}}};
    const std::array peer_b_mounts{eawr::vfs::MountSpec{"base", peer_root / "base", "data", {}}};
    auto peer_a = eawr::vfs::Vfs::mount(peer_a_mounts);
    auto peer_b = eawr::vfs::Vfs::mount(peer_b_mounts);
    expect(bool(peer_a) && bool(peer_b), "sound identity peer fixtures mount");
    if (peer_a && peer_b) {
        const auto names_a = skirmish::identity_sfx_event_names(peer_a.value());
        const auto names_b = skirmish::identity_sfx_event_names(peer_b.value());
        expect(names_a == names_b && names_a.contains("SHARED_EVENT") && !names_a.contains("EVENT_X"),
            "an included Revised presentation file gives both peers the lower copy's names, so the same missing-name decision");
        const auto digest_a = skirmish::read_data_identity(peer_a.value());
        const auto digest_b = skirmish::read_data_identity(peer_b.value());
        expect(digest_a && digest_b && digest_a.value().ai_data_digest == digest_b.value().ai_data_digest,
            "the two peers' data identity is equal");
    }
    eawr::testing::remove_temp_directory(peer_root);
}

// The committed replay of the M2 start, without the game.
void committed_fixture(const std::filesystem::path& fixtures) {
    const auto bytes = read_file(fixtures / "m2-start.eawr-replay");
    expect(bytes.has_value(), "m2-start fixture is readable");
    if (!bytes) return;
    const auto replay = tactical::parse_replay(*bytes, "m2-start.eawr-replay");
    expect(static_cast<bool>(replay), "m2-start fixture parses");
    if (!replay) return;
    const auto& setup = replay.value().setup;
    expect(replay.value().commands.empty() && replay.value().final_tick_count == 30, "setup alone, 30 ticks");
    expect(hex(setup.content_identity) == m2_content_identity, "content identity is the FoC unit-table identity");
    expect(setup.seed == skirmish::m2_fixture().seed, "fixture seed");
    expect(setup.players.size() == 7 && setup.units.size() == 64 && setup.squadrons.size() == 5,
           "7 players (#272), 37 units and the 27 craft of 5 squadrons (#75)");
    const auto session = tactical::TacticalSession::from_replay(replay.value());
    expect(session && session.value().state_sha256() == m2_tick_zero_state, "pinned tick-zero state hash");
    const auto census = skirmish::census_json(setup, nullptr);
    expect(census && census.value().find(std::string(m2_tick_zero_state)) != std::string::npos,
           "the census from the replay carries the tick-zero hash");
}
} // namespace

using namespace skirmish_start_test_support;

int main(const int argc, char** argv) {
    const bool installed = argc == 3 && std::string_view(argv[2]) == "--installed";
    if (argc != 2 && !installed) {
        std::cerr << "usage: skirmish_start_tests <fixtures directory> [--installed]\n";
        return 2;
    }
    const std::filesystem::path fixtures(argv[1]);
    if (installed) {
        const auto root = environment("EAWR_EAW_GAME_ROOT");
        if (!root || root->empty()) return 77;
        foc_start(fixtures);
        return failures == 0 ? 0 : 1;
    }
    identity_sound_names();
    setup_contract(fixtures);
    synthetic_start();
    minimap_default_evidence();
    synthetic_special_sources();
    synthetic_tactical_super_weapon();
    synthetic_placed_start();
    synthetic_roster_gate();
    synthetic_lookup_only_types();
    synthetic_placement();
    synthetic_failures();
    replay_round_trip();
    synthetic_heights();
    committed_fixture(fixtures);
    if (failures != 0) {
        std::cerr << failures << " skirmish start check(s) failed\n";
        return 1;
    }
    std::cout << "skirmish start contracts passed\n";
    return 0;
}
