#include "skirmish_start_support.hpp"
#include "eawr/vfs/vfs.hpp"
#include "setup_map_reference.hpp"
#include "setup_map_golden.hpp"
#include "eawr/data/retail_values.hpp"
#include "setup_facts_memory.hpp"
#include "../../src/skirmish/setup_workers.hpp"
#include "eawr/core/load_profile.hpp"
#include "eawr/data/tag_trace.hpp"
#include "eawr/presentation/ui/faction_display.hpp"
#include "eawr/core/result.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/sim/tactical/types.hpp"
#include "eawr/assets/assets.hpp"
#include "eawr/assets/map.hpp"
#include "eawr/sim/commands.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <ios>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace skirmish_start_test_support {
static void load_extractor_research(eawr::units::UnitTables& tables) {
    const auto directory = std::filesystem::temp_directory_path()
        / ("eawr-extractor-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    setup_map_golden::write_team_corpus(directory);
    {
        std::ofstream xml(directory / "xml/markers.xml");
        xml << R"(<Objects><SpaceUnit Name="Extractor"><Abilities SubObjectList="Yes">
            <Income_Stream_Ability Name="Yield"><Base_Income_Value>30</Base_Income_Value>
            <Base_Interval_In_Secs>1</Base_Interval_In_Secs></Income_Stream_Ability></Abilities></SpaceUnit>)";
        for (const int tier : {1, 2}) {
            xml << R"(<UpgradeObject Name="Extractor_Upgrade)" << tier << R"(">
                <Affiliation>Rebel, Empire</Affiliation>
                <Tactical_Build_Cost_Multiplayer>100</Tactical_Build_Cost_Multiplayer>
                <Tactical_Build_Time_Seconds>1</Tactical_Build_Time_Seconds>
                <Abilities SubObjectList="Yes"><Income_Stream_Mod_Ability Name="Increase">
                <Activation_Style>Skirmish_Automatic</Activation_Style>
                <Applicable_Unit_Types>Extractor</Applicable_Unit_Types>
                <Income_Multiplier>2</Income_Multiplier></Income_Stream_Mod_Ability></Abilities>)";
            if (tier == 1) xml << "<Next_Upgrade_Level_Type>Extractor_Upgrade2</Next_Upgrade_Level_Type>";
            else xml << "<Tactical_Build_Prerequisites>Extractor_Upgrade1</Tactical_Build_Prerequisites>"
                "<Previous_Upgrade_Level_Type>Extractor_Upgrade1</Previous_Upgrade_Level_Type>";
            xml << "</UpgradeObject>";
        }
        xml << R"(<UpgradeObject Name="Mixed_Extractor_Upgrade">
            <Affiliation>Rebel, Empire</Affiliation>
            <Tactical_Build_Cost_Multiplayer>100</Tactical_Build_Cost_Multiplayer>
            <Tactical_Build_Cost_Campaign>100</Tactical_Build_Cost_Campaign>
            <Tactical_Build_Time_Seconds>1</Tactical_Build_Time_Seconds>
            <Abilities SubObjectList="Yes">
            <Income_Stream_Mod_Ability Name="Empty">
                <Activation_Style>Combat_Automatic</Activation_Style>
                <Income_Multiplier>2</Income_Multiplier></Income_Stream_Mod_Ability>
            <Income_Stream_Mod_Ability Name="Matching">
                <Activation_Style>Combat_Automatic</Activation_Style>
                <Target_Stream_Source>Extractor</Target_Stream_Source>
                <Income_Multiplier>2</Income_Multiplier></Income_Stream_Mod_Ability>
            </Abilities></UpgradeObject>)";
        xml << "</Objects>";
    }
    const eawr::vfs::MountSpec mount{.layer_id="extractor", .data_root=directory, .loose_logical_prefix="data", .active_archives={}};
    auto fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
    expect(static_cast<bool>(fs), "WBP-25: extractor fixture mounts");
    if (fs) {
        auto catalog = eawr::data::load_catalog(fs.value(), eawr::data::Profile::foc);
        expect(static_cast<bool>(catalog), "WBP-25: extractor catalog loads");
        if (catalog) {
            eawr::units::LoadInput input;
            input.catalog = &catalog.value().catalog;
            input.filesystem = &fs.value();
            input.types = {"Extractor", "Extractor_Upgrade1", "Extractor_Upgrade2", "Mixed_Extractor_Upgrade"};
            auto loaded = eawr::units::load_unit_tables(input);
            expect(static_cast<bool>(loaded), "WBP-25: both tiers load");
            if (loaded) for (const auto& id : input.types) {
                const auto* row = loaded.value().find(id);
                expect(row && (id == "Extractor" ? !row->production.income.empty() : !row->production.income_bonuses.empty()),
                    "WBP-25: loaded stream or modifier");
                if (row) tables.units.push_back(*row);
            }
        }
    }
    std::filesystem::remove_all(directory);
}

void setup_contract(const std::filesystem::path& fixtures) {
    {
        auto tables = synthetic_tables();
        auto inputs = synthetic_inputs(tables);
        auto fixture = synthetic_fixture();
        // Observe both header paths at the start seam with identical lobby and type data.
        const auto modern = skirmish::build_start(fixture, inputs);
        expect(modern && std::any_of(modern.value().units.begin(), modern.value().units.end(), [](const auto& unit) {
            return unit.state.owner == 1 && unit.role == skirmish::UnitRole::fleet && unit.record == 2
                && unit.state.position == at(30, 40);
        }), "WSS-54: new markers select the first runtime team spawn for the first teammate");
        auto mixed = fixture;
        mixed.slots[1].team = 0;
        expect(!skirmish::build_start(mixed, inputs), "WSS-19: new-marker teammates must share a faction");
        inputs.new_markers = false;
        std::erase_if(inputs.placements, [](const auto& value) { return value.marker; });
        const auto spawn = [&](std::uint32_t record, const char* name, std::int32_t owner, Vec3 position) {
            auto value = marker(record, name, position, 0);
            value.owner_index = owner;
            value.owner_faction = "ignored synthetic label"; // Index, not a stale label, selects the faction.
            inputs.placements.push_back(std::move(value));
        };
        spawn(20, "PLAYER_0_SPAWN_POINT_MARKER", 0, at(1000, 2000));
        spawn(21, "PLAYER_0_SPAWN_POINT_MARKER", 1, at(-1000, -2000));
        spawn(22, "PLAYER_1_SPAWN_POINT_MARKER", 0, at(3000, 4000));
        spawn(23, "player_0_spawn_point_marker", 0, at(5000, 6000));
        auto station = object(24, "Station_A", "SpaceStructure", 0, "Rebel", at(7000, 8000), 90);
        inputs.placements.push_back(station);
        // Labels deliberately contradict faction grouping; legacy relationships remain faction-based.
        fixture.slots[1].team = 0;
        fixture.slots[2].team = 1;
        const auto legacy_start = skirmish::build_start(fixture, inputs);
        expect(static_cast<bool>(legacy_start), "WSS-19/54: legacy factions start without any team station or team spawn");
        if (legacy_start) {
            const auto& start = legacy_start.value();
            const auto unit_at = [&](std::uint32_t owner, skirmish::UnitRole role, std::uint32_t record, Vec3 position) {
                return std::any_of(start.units.begin(), start.units.end(), [&](const auto& unit) {
                    return unit.state.owner == owner && unit.role == role && unit.record == record && unit.state.position == position;
                });
            };
            expect(unit_at(1, skirmish::UnitRole::free_unit, 23, at(5000, 6000))
                && unit_at(1, skirmish::UnitRole::fleet, 20, at(1000, 2000)),
                "WSS-54: legacy companies cycle the matching faction's zero-index spawn set");
            expect(unit_at(2, skirmish::UnitRole::free_unit, 21, at(-1000, -2000))
                && unit_at(3, skirmish::UnitRole::fleet, 22, at(3000, 4000)),
                "WSS-54: enemy owner filtering and same-faction ordinal choose distinct authored starts");
            expect(unit_at(1, skirmish::UnitRole::station, 24, at(7000, 8000)),
                "WSS-50: authored station stays live and maps to its faction's first installed player");
            expect(std::any_of(start.units.begin(), start.units.end(), [](const auto& unit) {
                return unit.record == 8 && unit.state.owner == 2;
            }) && std::none_of(start.units.begin(), start.units.end(), [](const auto& unit) { return unit.record == 12; }),
                "WSS-50: authored playable ownership survives while absent-faction discardable objects are removed");
            expect(std::any_of(start.markers.begin(), start.markers.end(), [](const auto& value) {
                return value.player == 1 && value.use == skirmish::MarkerUse::spawn && value.record == 23;
            }) && std::none_of(start.markers.begin(), start.markers.end(), [](const auto& value) {
                return value.player == 1 && value.use == skirmish::MarkerUse::spawn && value.record != 23;
            }), "WSS-54: camera and reinforcement facing retain the first selected legacy marker");
            expect(start.players[0].player.team_id == start.players[2].player.team_id
                && start.players[0].player.team_id != start.players[1].player.team_id,
                "WSS-19: legacy relationships follow faction independently of team labels");
        }
        // Removing the selected ordinal is a located project refusal, never a team-marker fallback.
        std::erase_if(inputs.placements, [](const auto& value) { return value.record == 22; });
        const auto missing = skirmish::build_start(fixture, inputs);
        expect(!missing && missing.error().logical_path == fixture.map
            && missing.error().message.find("slot 3") != std::string::npos
            && missing.error().message.find("PLAYER_1_SPAWN_POINT_MARKER") != std::string::npos,
            "WSS-54: unsupported legacy marker set refuses with the map, player and marker name");
        // The validation rule is about authored order, never literal faction names.
        std::swap(inputs.factions[1], inputs.factions[2]);
        const auto absent = skirmish::build_start(fixture, inputs);
        expect(!absent && absent.error().logical_path == fixture.map
            && absent.error().message.find("indices 0 and 1") != std::string::npos,
            "WSS-19: changing authored faction order changes the required legacy factions");
    }
    // WSS-25/52: chosen cash reaches all playable factions without an AI income multiplier.
    {
        auto tables = synthetic_tables();
        for (const auto* tag : {"MP_Default_Credits", "Tactical_Build_Time_Multiplier", "Space_Elevated_Vulnerability_Factor",
            "Space_Elevated_Vulnerability_Duration", "Space_Reinforcement_Collision_Check_Distance"})
            tables.constants.scalars.push_back({tag, whole(std::string_view(tag) == "MP_Default_Credits" ? 6000
                : std::string_view(tag) == "Space_Elevated_Vulnerability_Factor" ? -1 : 1), {}});
        tables.ai_credit_multiplier = whole(2);
        auto inputs = synthetic_inputs(tables);
        inputs.match_defaults.credits = whole(6000);
        for (auto& faction : inputs.factions) faction.space_unit_cap = 25;
        for (const bool free_units : {false, true}) for (const auto credits : {2750, 4750, 11750, 6000}) {
            auto fixture = synthetic_fixture();
            fixture.match = inputs.match_defaults;
            fixture.match->credits = whole(credits);
            fixture.match->free_starting_units = free_units;
            const auto start = skirmish::build_start(fixture, inputs);
            expect(static_cast<bool>(start), "WSS-52: selected-credit fixture starts with either roster policy");
            if (!start) continue;
            const auto rules = skirmish::economy_rules(start.value(), inputs, tables);
            expect(rules && rules.value().players.size() == fixture.slots.size(), "WSS-52: every occupied slot has an account");
            if (!rules) continue;
            for (const auto& player : start.value().players) if (player.lobby)
                expect(player.credits == credits && rules.value().player(player.player.player_id)
                    && rules.value().player(player.player.player_id)->credits == whole(credits),
                    "WSS-52: selected cash is independent of faction, team station, free forces and AI income scaling");
            auto setup = skirmish::recording_setup(fixture, start.value());
            const auto encoded = tactical::write_replay({setup, 30, {}});
            const auto decoded = encoded ? tactical::parse_replay(encoded.value())
                : eawr::core::Result<tactical::TacticalReplay>::failure(encoded.error());
            expect(decoded && decoded.value().setup.skirmish && decoded.value().setup.skirmish->match.credits == whole(credits),
                "WSS-52: the replay header records the selected amount exactly");
            if (decoded) {
                const auto rebound_fixture = skirmish::replay_fixture(fixture, inputs, decoded.value().setup);
                const auto rebound = rebound_fixture ? skirmish::build_start(rebound_fixture.value(), inputs)
                    : eawr::core::Result<skirmish::SkirmishStart>::failure(rebound_fixture.error());
                const auto replay_rules = rebound ? skirmish::economy_rules(rebound.value(), inputs, tables)
                    : eawr::core::Result<tactical::EconomyRules>::failure(rebound.error());
                expect(replay_rules && replay_rules.value() == rules.value(), "WSS-52: replay reconstructs the same initial accounts");
            }
            if (credits == 6000 && free_units) {
                // Identity check against the former table-default grant, with the same recorded setup.
                auto previous = rules.value();
                for (auto& player : previous.players) player.credits = whole(6000);
                auto before = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, previous);
                auto after = tactical::TacticalSession::create(setup, {}, {}, {}, std::nullopt, {}, {}, {}, rules.value());
                expect(before && after, "WSS-52: both default-grant sessions start");
                if (!before || !after) continue;
                const eawr::sim::InlineExecutor executor;
                for (unsigned frame = 0; frame < 8; ++frame) {
                    expect(before.value().step(executor) && after.value().step(executor), "WSS-52: default identity ticks");
                    expect(before.value().state_sha256() == after.value().state_sha256(), "WSS-52: default sim hashes stay identical");
                }
                const auto old_bytes = tactical::write_replay(before.value().record());
                const auto new_bytes = tactical::write_replay(after.value().record());
                expect(old_bytes && new_bytes && old_bytes.value() == new_bytes.value(), "WSS-52: default replay bytes stay identical");
            }
        }
    }
    {
        std::vector<unsigned> visits(13);
        unsigned launches{};
        const auto worker_errors = eawr::skirmish::detail::run_setup_map_workers(visits.size(), 8,
            [&](const std::size_t index) {
                ++visits[index];
                if (index == 2 || index == 11) throw std::runtime_error(std::to_string(index));
            }, [&](std::function<void()> work) {
                if (++launches == 2) throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
                return std::async(std::launch::async, std::move(work));
            });
        expect(std::all_of(visits.begin(), visits.end(), [](const auto n) { return n == 1; }),
            "thread-launch fallback and work exceptions leave no record unprocessed");
        const auto first = std::find_if(worker_errors.begin(), worker_errors.end(), [](const auto& error) { return error != nullptr; });
        expect(first == worker_errors.begin() + 2 && worker_errors[11] != nullptr,
            "worker errors are retained in record order independently of scheduling");
        if (first != worker_errors.end()) {
            try { std::rethrow_exception(*first); }
            catch (const std::runtime_error& error) { expect(std::string_view(error.what()) == "2", "first ordered error propagates"); }
        }
    }
    {
        // The records round-trip every field (a field added to SetupMap or MapLobbyMetadata without a codec change fails the
        // designated initializers below under -Werror, and then this comparison).
        eawr::skirmish::SetupMap entry{
            .path = "data/art/maps/a.ted", .name = "(4) Name",
            .teams = {{0, {"Rebel", "Empire"}, 3U}, {1, {"Empire"}, std::nullopt}},
            .unavailable = "reason", .preview_path = {},
            .embedded_preview = {std::byte{1}, std::byte{0}, std::byte{255}},
            .metadata = {.capacity = 4U, .levels = 2U, .owner = 1U, .terrain = 5U, .game_types = std::string("Space"),
                         .custom = false, .new_markers = true,
                         .start_positions = std::vector<eawr::assets::Vec2f>{{-50.0F, 1.5F}, {50.0F, -0.25F}}},
            .display_name = "Name", .context_name = std::string("Kuat"),
            .domain = eawr::sim::tactical::BattleDomain::land, .legacy_factions = {"Rebel", "Empire", "Underworld"}};
        const auto bytes = eawr::skirmish::encode_setup_entry(entry);
        const auto back = eawr::skirmish::decode_setup_entry(bytes);
        expect(back && back->path == entry.path && back->name == entry.name && back->unavailable == entry.unavailable
            && back->embedded_preview == entry.embedded_preview && back->display_name == entry.display_name
            && back->context_name == entry.context_name && back->domain == entry.domain
            && back->legacy_factions == entry.legacy_factions && back->teams.size() == 2
            && back->teams[0].factions == entry.teams[0].factions && back->teams[0].spawn_capacity == 3U
            && back->teams[1].spawn_capacity == std::nullopt
            && back->metadata.capacity == 4U && back->metadata.levels == 2U && back->metadata.owner == 1U
            && back->metadata.terrain == 5U && back->metadata.game_types == "Space" && back->metadata.custom == false
            && back->metadata.new_markers == true && back->metadata.start_positions && back->metadata.start_positions->size() == 2
            && (*back->metadata.start_positions)[0].x == -50.0F && (*back->metadata.start_positions)[1].y == -0.25F,
            "a setup entry round-trips through its stored record");
        expect(eawr::skirmish::encode_setup_entry(*back) == bytes, "a decoded entry encodes to the same bytes");
        for (std::size_t cut = 0; cut + 1 < bytes.size(); cut += 7)
            expect(!eawr::skirmish::decode_setup_entry(std::span(bytes.data(), cut)), "a truncated entry record is refused");
        auto padded = bytes; padded.push_back(0);
        expect(!eawr::skirmish::decode_setup_entry(padded), "an entry record with trailing bytes is refused");
        auto wrong = bytes; wrong[0] = 99;
        expect(!eawr::skirmish::decode_setup_entry(wrong), "an entry record of another format is refused");
        eawr::assets::Map header;
        header.kind = eawr::assets::MapKind::space;
        header.lobby = entry.metadata;
        const auto header_bytes = eawr::skirmish::encode_setup_header_facts(header);
        const auto header_back = eawr::skirmish::decode_setup_header_facts(header_bytes);
        expect(header_back && header_back->kind == header.kind && header_back->lobby.capacity == 4U
            && header_back->lobby.game_types == "Space" && header_back->lobby.start_positions
            && header_back->lobby.start_positions->size() == 2, "header facts round-trip");
        for (std::size_t cut = 0; cut + 1 < header_bytes.size(); cut += 5)
            expect(!eawr::skirmish::decode_setup_header_facts(std::span(header_bytes.data(), cut)), "a truncated header record is refused");
    }
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-setup-team-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        setup_map_golden::write_team_corpus(directory);
        const eawr::vfs::MountSpec mount{.layer_id="synthetic-team",.data_root=directory,.loose_logical_prefix="data",.active_archives={}};
        auto fs=eawr::vfs::Vfs::mount(std::span(&mount,1));
        expect(static_cast<bool>(fs), "synthetic team map mounts");
        if (fs) {
            const eawr::data::Catalog empty;
            auto catalog=eawr::data::load_catalog(fs.value(),eawr::data::Profile::foc);
            expect(static_cast<bool>(catalog), "synthetic marker catalog loads");
            for (const bool populated : {false,true}) {
                if (populated && !catalog) continue;
                const auto& selected=populated?catalog.value().catalog:empty;
                const auto golden=setup_map_golden::read(fixtures/(populated?"setup-map-eager-team.sha256":"setup-map-eager-empty-catalog.sha256"));
                expect(golden.size()==2, "pre-change synthetic list and fixture/input hashes are available");
                for (const unsigned workers : {1U,2U,4U,8U}) {
                    eawr::core::load_profile::Recording profile;
                    auto* previous=eawr::core::load_profile::active;
                    eawr::core::load_profile::active=&profile;
                    const auto maps=skirmish::setup_maps(fs.value(),selected,{},workers);
                    eawr::core::load_profile::active=previous;
                    expect(profile.costs[static_cast<std::size_t>(eawr::core::load_profile::Phase::map)].calls==1,
                        "parallel picker retains one caller-thread map-profile phase");
                    const auto list=golden.find("@maps");
                    expect(maps && list!=golden.end() && setup_map_golden::map_digest(maps.value())==list->second.map,
                        "synthetic map bytes match pre-change code on every worker count");
                    if (!maps) continue;
                    for (const auto& map:maps.value()) {
                        const auto row=golden.find(map.path);
                        const auto actual=setup_map_golden::row(map,fs.value(),selected);
                        if (row==golden.end() || actual!=row->second) {
                            std::cerr << "SETUP_MAP_ACTUAL " << map.path << ' ' << actual.map << ' '
                                      << actual.fixture << ' ' << actual.inputs << '\n';
                        }
                        expect(row!=golden.end() && actual==row->second,
                            "synthetic chosen fixture, full inputs and diagnostic bytes match frozen pre-change hashes");
                        if (populated) expect(map.unavailable.empty() && map.teams.size()==2
                            && map.teams[0].spawn_capacity==1U && map.teams[1].spawn_capacity==1U
                            && map.teams[0].factions==std::vector<std::string>{"Rebel","Empire"},
                            "synthetic station/spawn records expose both supported authored teams");
                    }
                }
            }
            // #6948: the setup list's persistent facts. A list built with a store is the list built without one; a second list
            // is served from the store (no map opened or decoded: it puts nothing and every lookup hits); a changed map
            // file or changed catalog content is a miss; a record this build cannot read is a miss.
            if (catalog) {
                const auto& selected = catalog.value().catalog;
                const auto golden = setup_map_golden::read(fixtures / "setup-map-eager-team.sha256");
                const auto list = golden.find("@maps");
                const auto digest_of = [&](const std::vector<eawr::skirmish::SetupMap>& maps) { return setup_map_golden::map_digest(maps); };
                setup_facts_test::MemoryFacts store;
                const auto cold = skirmish::setup_maps(fs.value(), selected, {}, 4, &store);
                expect(cold && list != golden.end() && digest_of(cold.value()) == list->second.map,
                    "a list built with an empty facts store is the frozen pre-change list");
                expect(store.puts["map-header"] == 1 && store.puts["space-entry"] == 1 && store.flushes == 1,
                    "the cold list stores the map's header facts and its entry, and flushes once");
                const auto puts_after_cold = store.total_puts();
                const auto warm = skirmish::setup_maps(fs.value(), selected, {}, 4, &store);
                expect(warm && cold && digest_of(warm.value()) == digest_of(cold.value()), "the stored list is the cold list");
                expect(store.total_puts() == puts_after_cold && store.hits["map-header"] == 1 && store.hits["space-entry"] == 1,
                    "the second list is served from the store: nothing is put and every lookup hits");
                // A different worker count and a query the header rejects still give the same list / the same exclusion.
                const auto single = skirmish::setup_maps(fs.value(), selected, {}, 1, &store);
                expect(single && cold && digest_of(single.value()) == digest_of(cold.value()), "one worker serves the same stored list");
                skirmish::SetupMapQuery too_many;
                too_many.minimum_capacity = 99;
                const auto none = skirmish::setup_maps(fs.value(), selected, too_many, 2, &store);
                expect(none && none.value().empty() && store.total_puts() == puts_after_cold,
                    "an ineligible query is answered from the stored header facts alone");
                // A record that cannot be decoded is a miss: the list is built again, the same.
                store.corrupt = true;
                const auto healed = skirmish::setup_maps(fs.value(), selected, {}, 2, &store);
                store.corrupt = false;
                expect(healed && cold && digest_of(healed.value()) == digest_of(cold.value()) && store.puts["space-entry"] == 2,
                    "an unreadable stored entry is rebuilt and stored again");
                // The map file changes (its modification time): that map misses, the list is the same.
                const auto map_file = directory / "art/maps/team_contract.ted";
                std::filesystem::last_write_time(map_file, std::filesystem::last_write_time(map_file) + std::chrono::hours(1));
                {
                    auto remounted = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                    auto reloaded = eawr::data::load_catalog(remounted.value(), eawr::data::Profile::foc);
                    expect(remounted && reloaded, "the touched corpus mounts again");
                    if (remounted && reloaded) {
                        const auto before = store.puts["space-entry"];
                        const auto touched = skirmish::setup_maps(remounted.value(), reloaded.value().catalog, {}, 2, &store);
                        expect(touched && cold && digest_of(touched.value()) == digest_of(cold.value())
                            && store.puts["space-entry"] == before + 1 && store.puts["map-header"] == 2,
                            "a map file with another modification time is read and stored again");
                    }
                }
                // The catalog's content changes (an XML file's modification time): the view's context differs, so the entry misses
                // while the map's own header facts still hit.
                const auto xml_file = directory / "xml/markers.xml";
                std::filesystem::last_write_time(xml_file, std::filesystem::last_write_time(xml_file) + std::chrono::hours(1));
                {
                    auto remounted = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                    auto reloaded = eawr::data::load_catalog(remounted.value(), eawr::data::Profile::foc);
                    expect(remounted && reloaded, "the corpus mounts again after an XML change");
                    if (remounted && reloaded) {
                        const auto entries = store.puts["space-entry"], headers = store.puts["map-header"];
                        const auto changed = skirmish::setup_maps(remounted.value(), reloaded.value().catalog, {}, 2, &store);
                        expect(changed && cold && digest_of(changed.value()) == digest_of(cold.value())
                            && store.puts["space-entry"] == entries + 1 && store.puts["map-header"] == headers,
                            "changed catalog content misses the entry and keeps the header facts");
                    }
                }
            }
            if (catalog) for (const float bad_position : {1.0e20F, std::numeric_limits<float>::quiet_NaN()}) {
                setup_map_golden::write_team_corpus(directory, 4, bad_position);
                auto invalid_fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                skirmish::Fixture invalid_fixture;
                invalid_fixture.map = "data/art/maps/team_contract.ted";
                const eawr::units::UnitTables tables;
                auto invalid = skirmish::read_start_inputs(invalid_fixture, invalid_fs.value(), catalog.value().catalog, tables);
                expect(invalid && invalid.value().placements.size() == 4, "bad TED position skips only its placement");
                if (invalid) expect(invalid.value().placement_load_notes.size() == 1
                    && invalid.value().placement_load_notes.front().code == "EAWR-LOAD-0452"
                    && invalid.value().placement_load_notes.front().message == "TED record 4 position does not convert to Q24"
                    && invalid.value().placement_load_notes.front().action == eawr::core::LoadAction::skipped_placement,
                    "bad TED position retains diagnostic in a load note");
                setup_map_golden::write_team_corpus(directory);
            }
            if (catalog) {
                skirmish::Fixture fixture;
                fixture.map = "data/art/maps/team_contract.ted";
                const auto missing_base = eawr::data::with_overrides(catalog.value().catalog,
                    std::array{eawr::data::ValueOverride{"Team_00_Space_Station", "Variant_Of_Existing_Type", {"Absent_Base"}}});
                const auto cycle = eawr::data::with_overrides(catalog.value().catalog,
                    std::array{eawr::data::ValueOverride{"Team_00_Space_Station", "Variant_Of_Existing_Type", {"Team_00_Space_Station"}}});
                const eawr::units::UnitTables empty_tables;
                {
                    // #6495: a start that reads its inputs twice reads the data identity once, and gets the same inputs.
                    namespace profile = eawr::core::load_profile;
                    profile::Recording recording;
                    std::optional<skirmish::DataIdentity> kept;
                    const auto read = [&](const eawr::vfs::Vfs& files) {
                        return skirmish::read_start_inputs(fixture, files, catalog.value().catalog, empty_tables, kept);
                    };
                    auto* const previous = std::exchange(profile::active, &recording);
                    const auto first = read(fs.value());
                    const auto second = read(fs.value());
                    profile::active = previous;
                    expect(recording.costs[static_cast<std::size_t>(profile::Phase::data_identity)].calls == 1,
                        "two reads of one start hash the Lua and XML files once");
                    const auto plain = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, empty_tables);
                    expect(plain && first && second && !plain.value().ai_data_digest.empty()
                        && skirmish::match_identity(plain.value()).sha256 == skirmish::match_identity(first.value()).sha256
                        && skirmish::match_identity(plain.value()).sha256 == skirmish::match_identity(second.value()).sha256
                        && setup_map_golden::digest(plain.value()) == setup_map_golden::digest(second.value()),
                        "a kept data identity gives the match identity of a fresh one");
                    // Another start keeps its own: a changed file is seen.
                    { std::ofstream(directory / "xml/identity_probe.xml") << "<Probe/>"; }
                    auto changed_fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                    kept.reset();
                    const auto changed = changed_fs ? read(changed_fs.value())
                        : eawr::core::Result<skirmish::StartInputs>::failure(changed_fs.error());
                    expect(changed && plain && changed.value().ai_data_digest != plain.value().ai_data_digest,
                        "the next start sees a changed XML file");
                    std::filesystem::remove(directory / "xml/identity_probe.xml");
                }
                const auto object_types = eawr::assets::object_type_catalog(catalog.value().catalog);
                const skirmish::DataIdentity identity{};
                skirmish::CampaignStartInputsCache common;
                common.object_types = &object_types;
                const auto fresh = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, empty_tables, identity);
                const auto initial = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, empty_tables, identity, common);
                const auto cached = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, empty_tables, identity, common);
                expect(fresh && initial && cached && common.common.has_value()
                    && setup_map_golden::digest(fresh.value()) == setup_map_golden::digest(cached.value()),
                    "cached campaign inputs preserve synthetic map and common facts");
                if (fresh && cached) {
                    expect(eawr::core::load_notes_json(fresh.value().placement_load_notes)
                            == eawr::core::load_notes_json(cached.value().placement_load_notes)
                        && fresh.value().new_markers == cached.value().new_markers
                        && fresh.value().land_victory_condition == cached.value().land_victory_condition
                        && fresh.value().land_fog_cell_size == cached.value().land_fog_cell_size
                        && fresh.value().land_fog_regrow_seconds == cached.value().land_fog_regrow_seconds
                        && ((!fresh.value().catalog_types && !cached.value().catalog_types)
                            || (fresh.value().catalog_types && cached.value().catalog_types
                                && *fresh.value().catalog_types == *cached.value().catalog_types))
                        && fresh.value().catalog_tech_levels && cached.value().catalog_tech_levels
                        && *fresh.value().catalog_tech_levels == *cached.value().catalog_tech_levels
                        && fresh.value().shared_id_tech_levels && cached.value().shared_id_tech_levels
                        && *fresh.value().shared_id_tech_levels == *cached.value().shared_id_tech_levels,
                        "cached campaign inputs preserve notes and remaining input fields");
                }
                {
                    std::ofstream broken(directory / "xml/gameconstants.xml", std::ios::trunc);
                    broken << "<GameConstants>";
                }
                auto broken_fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                if (broken_fs) {
                    skirmish::CampaignStartInputsCache empty_cache;
                    empty_cache.object_types = &object_types;
                    const auto original_error = skirmish::read_start_inputs(fixture, broken_fs.value(),
                        catalog.value().catalog, empty_tables, identity);
                    const auto cached_error = skirmish::read_start_inputs(fixture, broken_fs.value(),
                        catalog.value().catalog, empty_tables, identity, empty_cache);
                    expect(!original_error && !cached_error && !empty_cache.common
                        && eawr::core::format_diagnostic(original_error.error())
                            == eawr::core::format_diagnostic(cached_error.error()),
                        "invalid constants retain the original first refusal");
                }
                setup_map_golden::write_team_corpus(directory);
                expect(missing_base && cycle, "variant placement overlays are admitted");
                if (missing_base && cycle) {
                    const auto skipped = skirmish::read_start_inputs(fixture, fs.value(), missing_base.value(), empty_tables);
                    expect(skipped && skipped.value().placements.size() == 3
                        && std::any_of(skipped.value().placement_load_notes.begin(), skipped.value().placement_load_notes.end(), [](const auto& note) {
                            return note.code == "EAWR-XML-0008" && note.object == "Team_00_Space_Station"
                                && note.action == eawr::core::LoadAction::skipped_placement;
                        }), "missing variant base skips only the placement and records its diagnostic");
                    const auto kept = skirmish::read_start_inputs(fixture, fs.value(), cycle.value(), empty_tables);
                    expect(kept && fresh && kept.value().placements.size() == fresh.value().placements.size() && kept.value().placement_load_notes.empty(),
                        "RGC-74: a placement whose type is based on itself is kept, with the type's own values");
                }
                eawr::units::UnitTables tables;
                eawr::units::UnitType unit;
                unit.id = "Team_00_Space_Station";
                unit.table_order = 10;
                unit.movement.space_layer = "Capital";
                unit.footprint.space_obstacle = true;
                unit.footprint.hazard.nebula = true;
                tables.units.push_back(unit);
                auto bound = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, tables);
                // WHZ-01a: a field that is a live row (armed, or serving an automatic ability) stays in the battle.
                expect(bound && bound.value().placements.front().space_hazard, "a live row's hazard footprint binds the space hazard");
                if (bound) {
                    auto prop = bound.value().placements.front();
                    prop.element = "SpaceProp_Obstacle";
                    prop.marker = false;
                    expect(skirmish::is_map_object_placement(prop), "WHZ-01a: a live SpaceProp field is a map object");
                }
                tables.units.back().footprint.hazard.nebula = false;
                bound = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, tables);
                expect(bound && !bound.value().placements.front().space_hazard, "a live row without a hazard binds none");
                if (bound) {
                    auto prop = bound.value().placements.front();
                    prop.element = "SpaceProp";
                    prop.marker = false;
                    expect(!skirmish::is_map_object_placement(prop), "unit-only SpaceProp without a hazard remains dropped");
                    // The backdrop planets are SpaceProp variants (SpaceProp_LowOrbit, SpaceProp_PlanetScape): the
                    // view draws them, so the simulation must not also spawn them as map objects (a flat second
                    // planet in the battle plane beside the tilted one).
                    for (const char* variant : {"SpaceProp_LowOrbit", "SpaceProp_PlanetScape", "spaceprop_lowOrbit"}) {
                        prop.element = variant;
                        expect(!skirmish::is_map_object_placement(prop), "a SpaceProp variant remains view-only");
                    }
                    prop.element = "SpacePropeller";
                    expect(skirmish::is_map_object_placement(prop), "only the SpaceProp family is view-only");
                    // BHR-10: a marker stays a script view row unless its type authors an automatic ability.
                    prop.element = "Marker";
                    prop.marker = true;
                    expect(!skirmish::is_map_object_placement(prop), "a plain marker remains view-only");
                    prop.ability_source = true;
                    expect(skirmish::is_map_object_placement(prop), "BHR-10: a marker serving an automatic ability is a map object");
                }
                eawr::units::ObstacleType obstacle;
                obstacle.id = unit.id;
                obstacle.table_order = 1;
                obstacle.space_layer = "Capital";
                obstacle.footprint = unit.footprint;
                tables.obstacles.push_back(obstacle);
                bound = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, tables);
                expect(bound && bound.value().placements.front().space_hazard,
                    "earlier obstacle winner binds the hazard");
                tables.obstacles.back().table_order = 20;
                bound = skirmish::read_start_inputs(fixture, fs.value(), catalog.value().catalog, tables);
                expect(bound && !bound.value().placements.front().space_hazard,
                    "earlier unit winner does not bind the losing obstacle hazard");
            }
            for (const bool collision_unit : {false, true}) {
                setup_map_golden::write_team_corpus(directory, 4, 0.0F, 0.0F, true, collision_unit);
                auto collision_fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                auto collision_catalog = eawr::data::load_catalog(collision_fs.value(), eawr::data::Profile::foc);
                expect(static_cast<bool>(collision_catalog), "collision catalog loads");
                if (collision_catalog) {
                    skirmish::Fixture fixture;
                    fixture.map = "data/art/maps/team_contract.ted";
                    eawr::units::LoadInput load;
                    load.catalog = &collision_catalog.value().catalog;
                    load.filesystem = &collision_fs.value();
                    load.space_map = fixture.map;
                    load.types = {collision_unit ? "SYNTH_OIVRHNPFF4K4" : "Fixture_Rebel"};
                    auto tables = eawr::units::load_unit_tables(load);
                    expect(static_cast<bool>(tables), "collision map unit tables load");
                    if (tables) {
                        expect(std::any_of(tables.value().obstacles.begin(), tables.value().obstacles.end(), [](const auto& obstacle) {
                            return obstacle.id == "SYNTH_QLU1MOI5PTT3";
                        }), "map collection retains first catalog candidate");
                        const auto bound = skirmish::read_start_inputs(fixture, collision_fs.value(), collision_catalog.value().catalog, tables.value());
                        expect(bound && bound.value().placements.back().type == "SYNTH_QLU1MOI5PTT3"
                            && std::any_of(bound.value().placement_load_notes.begin(), bound.value().placement_load_notes.end(), [](const auto& note) {
                                return note.code == "EAWR-LOAD-0455" && note.effective_value == "SYNTH_QLU1MOI5PTT3";
                            }), "tactical placement selects and reports the same collision winner");
                    }
                }
                setup_map_golden::write_team_corpus(directory);
            }
            if (catalog) {
                setup_map_golden::write_team_corpus(directory, 4, 0.0F, 1.0e20F);
                auto invalid_fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                skirmish::Fixture invalid_fixture;
                invalid_fixture.map = "data/art/maps/team_contract.ted";
                const eawr::units::UnitTables tables;
                auto invalid = skirmish::read_start_inputs(invalid_fixture, invalid_fs.value(), catalog.value().catalog, tables);
                expect(invalid && invalid.value().placements.size() == 4, "bad TED orientation skips only its placement");
                if (invalid) expect(invalid.value().placement_load_notes.size() == 1
                    && invalid.value().placement_load_notes.front().code == "EAWR-LOAD-0453"
                    && invalid.value().placement_load_notes.front().action == eawr::core::LoadAction::skipped_placement,
                    "bad TED orientation retains its diagnostic in a load note");
                setup_map_golden::write_team_corpus(directory);
            }
            if (catalog) for (const auto capacity : {9U, 8U}) {
                setup_map_golden::write_team_corpus(directory, capacity);
                auto network_fs = eawr::vfs::Vfs::mount(std::span(&mount, 1));
                expect(static_cast<bool>(network_fs), "synthetic network fixture map mounts");
                if (!network_fs) continue;
                skirmish::FixtureOptions network_options;
                network_options.map = "data/art/maps/team_contract.ted";
                network_options.slots.emplace();
                for (std::uint32_t owner = 1; owner <= 9; ++owner)
                    network_options.slots->push_back({owner, "Rebel", owner <= 5 ? 0U : 1U, true, {}, owner - 1});
                const auto fixture = skirmish::fixture_from_options(network_options, network_fs.value(), catalog.value().catalog);
                expect(capacity == 9 ? fixture && fixture.value().slots.size() == 9 : !fixture,
                    "network fixture handoff accepts nine owners only within authored capacity");
                if (capacity == 9 && fixture) {
                    // DC-7 #8374: fixture_from_options carries the host's cheats flag from the agreed options into the
                    // Fixture (the battle's debug permission, replay header tag 21); off unless the host turned it on.
                    expect(!fixture.value().cheats_permitted, "a network fixture starts with cheats off");
                    auto cheats = network_options; cheats.cheats_permitted = true;
                    const auto cheat_fixture = skirmish::fixture_from_options(cheats, network_fs.value(), catalog.value().catalog);
                    expect(cheat_fixture && cheat_fixture.value().cheats_permitted,
                        "fixture_from_options copies the host's cheats flag into the fixture");
                }
                network_options.slots->push_back({10, "Rebel", 1, true, {}, 0});
                expect(!skirmish::fixture_from_options(network_options, network_fs.value(), catalog.value().catalog),
                    "network fixture handoff refuses a tenth owner");
            }
        }
        std::filesystem::remove_all(directory);
    }
    // R-SETUP-01: a nine-position local map carries every occupied seat into battle startup.
    {
        const auto tables = synthetic_tables();
        auto inputs = synthetic_inputs(tables);
        for (std::uint32_t colour = static_cast<std::uint32_t>(inputs.lobby_colours.size()); colour < 9; ++colour)
            inputs.lobby_colours.push_back({"Test_Colour_" + std::to_string(colour), {10, 11, 12}});
        skirmish::SetupMap map;
        map.path = inputs.map;
        map.metadata.capacity = 9;
        map.metadata.new_markers = true;
        map.metadata.start_positions = std::vector<eawr::assets::Vec2f>(9);
        map.teams = {{0, {"Rebel"}}, {1, {"Empire"}}};
        skirmish::SetupSelection selection;
        selection.map = map.path;
        for (std::uint32_t row = 3; row <= 9; ++row)
            selection.slots.push_back({row, "Empire", 1, false, {}});
        const std::array maps{map};
        expect(skirmish::setup_row_count(map) == 9, "nine-position map offers nine local rows");
        const auto options = skirmish::setup_options(selection, maps);
        expect(options && options.value().slots->size() == 9, "nine occupied local rows produce nine start slots");
        if (options) {
            auto fixture = synthetic_fixture();
            fixture.slots = *options.value().slots;
            const auto start = skirmish::build_start(fixture, inputs);
            expect(start && std::count_if(start.value().players.begin(), start.value().players.end(),
                [](const auto& player) { return player.lobby; }) == 9,
                "local battle startup retains all nine lobby seats");
        }
        selection.slots.push_back({10, "Empire", 1, false, {}});
        expect(!skirmish::setup_options(selection, maps), "local start rejects an unauthored tenth seat");
        const auto tenth = skirmish::setup_options(selection, maps);
        expect(!tenth && tenth.error().message.find("at most 9 players") != std::string::npos
                && tenth.error().message.find("authored capacity 9") != std::string::npos
                && tenth.error().message.find("10 were selected") != std::string::npos,
            "#6737: the over-capacity refusal names the usable rows, the authored capacity and the seat count");
    }
    // #6737: a campaign-battle map (authored capacity 1, as mods ship them under stock multiplayer names)
    // refuses a two-player start and says why.
    {
        skirmish::SetupMap map;
        map.path = "data/art/maps/synthetic_single_player.ted";
        map.metadata.capacity = 1;
        map.metadata.new_markers = true;
        map.metadata.start_positions = std::vector<eawr::assets::Vec2f>(2);
        map.teams = {{0, {"Rebel"}}, {1, {"Empire"}}};
        skirmish::SetupSelection selection;
        selection.map = map.path;
        selection.slots.clear();
        selection.slots.push_back({1, "Rebel", 0, true, {}});
        selection.slots.push_back({2, "Empire", 1, false, {}});
        const std::array maps{map};
        const auto options = skirmish::setup_options(selection, maps);
        expect(!options && options.error().message.find("authored player capacity is 1") != std::string::npos
                && options.error().message.find("at least 2 players") != std::string::npos,
            "#6737: a capacity-1 map refuses a skirmish start and names its authored capacity");
    }
    // WSS-54: six-player capacity is independent of three spawn markers per team.
    {
        auto tables = synthetic_tables();
        for (const auto* tag : {"MP_Default_Credits", "Tactical_Build_Time_Multiplier", "Space_Elevated_Vulnerability_Factor",
            "Space_Elevated_Vulnerability_Duration", "Space_Reinforcement_Collision_Check_Distance"})
            tables.constants.scalars.push_back({tag, whole(std::string_view(tag) == "MP_Default_Credits" ? 1000
                : std::string_view(tag) == "Space_Elevated_Vulnerability_Factor" ? -1 : 1), {}});
        tables.ai_credit_multiplier = whole(1);
        auto inputs = synthetic_inputs(tables);
        inputs.match_defaults.credits = whole(4750);
        inputs.placements.pop_back();
        inputs.placements.push_back(marker(15, "Team_00_Spawn_Point_Marker", at(50, 60), 90));
        inputs.placements.push_back(marker(16, "Team_01_Spawn_Point_Marker", at(-30, -40), 225));
        inputs.placements.push_back(marker(17, "Team_01_Spawn_Point_Marker", at(-50, -60), 270));
        for (auto& faction : inputs.factions) faction.space_unit_cap = 25;
        for (auto& forces : inputs.faction_forces) forces.garrison_delay_frames = 600;
        for (std::uint32_t colour = 3; colour < 6; ++colour)
            inputs.lobby_colours.push_back({"Test_Colour_" + std::to_string(colour), {10, 11, 12}});
        skirmish::SetupMap map;
        map.path = inputs.map;
        map.metadata.capacity = 6;
        map.metadata.new_markers = true;
        map.metadata.start_positions = std::vector<eawr::assets::Vec2f>(2);
        map.teams = {{0, {"Rebel", "Empire"}, 3}, {1, {"Rebel", "Empire"}, 3}};
        const std::array maps{map};
        for (const std::uint32_t first_team_players : {2U, 4U}) {
            skirmish::SetupSelection selection;
            selection.map = map.path;
            selection.slots.clear();
            for (std::uint32_t row = 1; row <= 6; ++row) {
                const bool rebel = row <= first_team_players;
                selection.slots.push_back({row, rebel ? "Rebel" : "Empire", rebel ? 0U : 1U, row == 1, {}});
            }
            const auto options = skirmish::setup_options(selection, maps);
            expect(static_cast<bool>(options), "WSS-54: six-player lobby accepts both 2v4 and 4v2");
            if (!options) continue;
            auto fixture = synthetic_fixture();
            fixture.slots = *options.value().slots;
            const auto start = skirmish::build_start(fixture, inputs);
            expect(static_cast<bool>(start), "WSS-54: uneven six-player battle builds");
            if (!start) continue;
            const auto overflow_player = first_team_players == 2 ? 6U : 4U;
            expect(std::count_if(start.value().players.begin(), start.value().players.end(),
                [](const auto& player) { return player.lobby; }) == 6,
                "WSS-54: all six occupied players survive startup");
            expect(std::count_if(start.value().units.begin(), start.value().units.end(),
                [](const auto& unit) { return unit.role == skirmish::UnitRole::station; }) == 2,
                "WSS-54/61: overflow does not duplicate shared stations");
            expect(std::none_of(start.value().units.begin(), start.value().units.end(),
                [&](const auto& unit) { return unit.state.owner == overflow_player; })
                && std::none_of(start.value().markers.begin(), start.value().markers.end(),
                    [&](const auto& marker) { return marker.player == overflow_player; })
                && std::none_of(start.value().setup.free_garrisons.begin(), start.value().setup.free_garrisons.end(),
                    [&](const auto& binding) { return binding.player == overflow_player; }),
                "WSS-54: overflow has no fleet, marker or free-garrison binding");
            for (const auto& slot : fixture.slots) {
                if (slot.slot == overflow_player) continue;
                expect(std::count_if(start.value().markers.begin(), start.value().markers.end(), [&](const auto& marker) {
                    return marker.use == skirmish::MarkerUse::spawn && marker.player == slot.slot;
                }) == 1, "WSS-54: each supported teammate retains one distinct spawn");
            }
            const auto economy = skirmish::economy_rules(start.value(), inputs, tables);
            expect(economy && economy.value().players.size() == 6,
                "WSS-54: overflow retains its economy account");
            if (!economy) continue;
            const auto* account = economy.value().player(overflow_player);
            expect(account && account->credits == whole(4750) && account->population_cap == 25
                && account->reinforcement_yaw == Fixed{}, "WSS-54: overflow retains credits, cap and default facing");
            expect(std::all_of(economy.value().players.begin(), economy.value().players.end(), [](const auto& player) {
                return player.credits == whole(4750);
            }), "WSS-52: every human and AI receives selected cash, including overflow and shared-station teammates");
            std::string expected_hash;
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                auto session = tactical::TacticalSession::create(start.value().setup, {}, {}, {}, std::nullopt, {}, {}, {}, economy.value());
                expect(static_cast<bool>(session), "WSS-54: uneven lobby activates a six-ledger session");
                if (!session) continue;
                expect(session.value().ledgers().size() == 6, "WSS-54: every player has a ledger");
                eawr::platform::ThreadWorkerAdapter pool(workers);
                for (int tick = 0; tick < 8; ++tick) expect(static_cast<bool>(session.value().step(pool)), "WSS-54: uneven session ticks");
                if (expected_hash.empty()) expected_hash = session.value().state_sha256();
                expect(session.value().state_sha256() == expected_hash, "WSS-54: uneven start agrees on 1/2/4/8 workers");
            }
        }
    }
    // WSS-54: modded station-only teams are admitted; all their members overflow.
    {
        auto tables = synthetic_tables();
        for (const auto* tag : {"MP_Default_Credits", "Tactical_Build_Time_Multiplier", "Space_Elevated_Vulnerability_Factor",
            "Space_Elevated_Vulnerability_Duration", "Space_Reinforcement_Collision_Check_Distance"})
            tables.constants.scalars.push_back({tag, whole(std::string_view(tag) == "MP_Default_Credits" ? 1000
                : std::string_view(tag) == "Space_Elevated_Vulnerability_Factor" ? -1 : 1), {}});
        tables.ai_credit_multiplier = whole(1);
        auto inputs = synthetic_inputs(tables);
        inputs.placements.erase(inputs.placements.begin() + 4);
        for (auto& faction : inputs.factions) faction.space_unit_cap = 25;
        auto fixture = synthetic_fixture();
        fixture.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}}, {3, "Empire", 1, false, {}}};
        const auto start = skirmish::build_start(fixture, inputs);
        expect(static_cast<bool>(start), "WSS-54: a station-only team with two overflow members starts");
        if (start) {
            expect(std::count_if(start.value().units.begin(), start.value().units.end(), [](const auto& unit) {
                return unit.state.owner == 2 && unit.role == skirmish::UnitRole::station;
            }) == 1 && std::none_of(start.value().units.begin(), start.value().units.end(), [](const auto& unit) {
                return (unit.state.owner == 2 || unit.state.owner == 3) && unit.role != skirmish::UnitRole::station;
            }), "WSS-54/61: the all-overflow team retains its one shared station and no fleet");
            const auto economy = skirmish::economy_rules(start.value(), inputs, tables);
            expect(economy && economy.value().players.size() == 3
                && economy.value().player(2) && economy.value().player(3)
                && economy.value().player(2)->reinforcement_yaw == Fixed{}
                && economy.value().player(3)->reinforcement_yaw == Fixed{},
                "WSS-54: every member of a zero-spawn team keeps its independent account and project default yaw");
        }
    }
    // WSS-54/61: a 2v2 roster shares two team stations and has four distinct spawns.
    {
        const auto tables = synthetic_tables();
        auto inputs = synthetic_inputs(tables);
        inputs.placements.pop_back(); // one station for each of the two teams
        inputs.placements.push_back(marker(15, "Team_01_Spawn_Point_Marker", at(-30, -40), 225));
        inputs.lobby_colours.push_back({"MP_Color_Orange", {10, 11, 12}});
        auto fixture = synthetic_fixture();
        fixture.slots.push_back({4, "Empire", 1, false, {}});
        const auto start = skirmish::build_start(fixture, inputs);
        expect(static_cast<bool>(start), "2v2 starts with one station and two spawns per team");
        if (start) {
            std::vector<tactical::PlayerId> station_owners, spawn_owners;
            for (const auto& unit : start.value().units)
                if (unit.role == skirmish::UnitRole::station) station_owners.push_back(unit.state.owner);
            for (const auto& entry : start.value().markers)
                if (entry.use == skirmish::MarkerUse::spawn) spawn_owners.push_back(entry.player);
            std::sort(spawn_owners.begin(), spawn_owners.end());
            expect(station_owners == std::vector<tactical::PlayerId>{1, 2}, "2v2 team stations belong to first teammates");
            expect(spawn_owners == std::vector<tactical::PlayerId>{1, 2, 3, 4}, "all four players receive distinct spawns");
            expect(start.value().players[3].colour->constant == "MP_Color_Orange", "fourth player's authored colour survives start");
            std::string expected;
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                eawr::platform::ThreadWorkerAdapter pool(workers);
                auto session = tactical::TacticalSession::create(start.value().setup, skirmish::sensor_table(tables));
                expect(static_cast<bool>(session), "2v2 session accepts all players");
                if (!session) continue;
                for (int tick = 0; tick < 8; ++tick) expect(static_cast<bool>(session.value().step(pool)), "2v2 ticks succeed");
                if (expected.empty()) expected = session.value().state_sha256();
                expect(session.value().state_sha256() == expected, "2v2 is deterministic on 1/2/4/8 workers");
                const auto bytes = tactical::write_replay(session.value().record());
                const auto replay = bytes ? tactical::parse_replay(bytes.value())
                    : eawr::core::Result<tactical::TacticalReplay>::failure(bytes.error());
                expect(replay && replay.value().setup == start.value().setup, "2v2 replay preserves team and player setup");
            }
        }
        auto overflow = fixture; overflow.slots.back().team = 0; overflow.slots.back().faction = "Rebel";
        const auto overflow_start = skirmish::build_start(overflow, inputs);
        expect(overflow_start && std::none_of(overflow_start.value().units.begin(), overflow_start.value().units.end(),
            [](const auto& unit) { return unit.state.owner == 4; }),
            "WSS-54: a third teammate on two spawns starts without a fleet or duplicate station");
        // Custom maps may author four starts; stock maps author at most three.
        fixture.slots[1].faction = "Rebel";
        for (std::uint32_t team = 2; team < 4; ++team) {
            auto station = marker(20 + team * 2, "Team_0" + std::to_string(team) + "_Space_Station", at(1000 * team, 0), 0);
            station.marker_for = {{"Station_A", "Rebel"}};
            inputs.placements.push_back(station);
            inputs.placements.push_back(marker(21 + team * 2, "Team_0" + std::to_string(team) + "_Spawn_Point_Marker", at(1000 * team, 100), 0));
            fixture.slots[team].team = team;
            fixture.slots[team].faction = "Rebel";
        }
        for (const std::size_t count : {3U, 4U}) {
            auto free_for_all = fixture; free_for_all.slots.resize(count);
            const auto built = skirmish::build_start(free_for_all, inputs);
            expect(built && std::count_if(built.value().units.begin(), built.value().units.end(),
                [](const auto& unit) { return unit.role == skirmish::UnitRole::station; }) == static_cast<int>(count),
                "three/four authored FFA teams each receive their station");
            if (!built) continue;
            std::vector<eawr::sim::EntityId> fleet;
            for (const auto& slot : free_for_all.slots) {
                const auto ship = std::find_if(built.value().units.begin(), built.value().units.end(),
                    [&](const auto& unit) { return unit.state.owner == slot.slot
                        && (unit.role == skirmish::UnitRole::fleet || unit.role == skirmish::UnitRole::free_unit); });
                expect(ship != built.value().units.end(), "every FFA player receives a fleet");
                if (ship != built.value().units.end()) fleet.push_back(ship->state.entity_id);
            }
            if (fleet.size() != count) continue;
            // WSS-62: same-faction FFA players remain hostile; fog belongs to each team.
            auto separated = built.value().setup;
            for (auto& unit : separated.units) unit.position = at(10000 * unit.owner, 0);
            const auto distant = tactical::TacticalSession::create(separated, skirmish::sensor_table(tables));
            expect(static_cast<bool>(distant), "separated FFA sensors bind");
            if (distant) {
                for (const auto& observer : free_for_all.slots) {
                    const auto visible = distant.value().snapshot()->visible_entities(observer.slot);
                    for (const auto& target : free_for_all.slots) {
                        expect(tactical::players_hostile(distant.value().snapshot()->players(), observer.slot, target.slot)
                            == (observer.slot != target.slot), "FFA hostility is pairwise and independent of faction");
                        const auto entity = fleet[target.slot - 1U];
                        expect((std::find(visible.begin(), visible.end(), entity) != visible.end())
                            == (observer.slot == target.slot), "FFA teams do not share distant visibility");
                    }
                }
            }
            auto contact = separated;
            for (auto& unit : contact.units) unit.position = at(0, 0);
            const auto revealed = tactical::TacticalSession::create(contact, skirmish::sensor_table(tables));
            expect(static_cast<bool>(revealed), "FFA contact sensors bind");
            if (revealed) for (const auto& observer : free_for_all.slots) {
                const auto visible = revealed.value().snapshot()->visible_entities(observer.slot);
                for (const auto entity : fleet)
                    expect(std::find(visible.begin(), visible.end(), entity) != visible.end(),
                        "contact reveals every FFA fleet to every observer, including fourth team");
            }
            std::string expected;
            for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
                eawr::platform::ThreadWorkerAdapter pool(workers);
                auto session = tactical::TacticalSession::create(built.value().setup);
                expect(static_cast<bool>(session), "FFA session starts");
                if (!session) continue;
                for (int tick = 0; tick < 8; ++tick) expect(static_cast<bool>(session.value().step(pool)), "FFA session advances");
                if (expected.empty()) expected = session.value().state_sha256();
                expect(expected == session.value().state_sha256(), "FFA deterministic on 1/2/4/8 workers");
            }
        }
    }
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-setup-maps-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(directory / "art/maps");
        const auto write = [&](const char* name, std::uint32_t kind, std::uint32_t capacity, bool custom) {
            std::vector<unsigned char> root;
            const auto integer = [&](std::uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) root.push_back(static_cast<unsigned char>((value >> (8U * i)) & 255U));
            };
            const auto field = [&](unsigned char id, std::uint32_t value) { root.push_back(id); root.push_back(4); integer(value); };
            field(0, 0x0201); field(1, kind); field(2, capacity); field(3, 5);
            root.push_back(11); root.push_back(1); root.push_back(custom ? 1 : 0);
            const auto path = directory / "art/maps" / name;
            std::filesystem::create_directories(path.parent_path());
            std::ofstream file(path, std::ios::binary);
            const std::array<unsigned char, 4> zero{};
            file.write(reinterpret_cast<const char*>(zero.data()), 4);
            const auto size = static_cast<std::uint32_t>(root.size());
            for (unsigned i = 0; i < 4; ++i) file.put(static_cast<char>((size >> (8U * i)) & 255U));
            file.write(reinterpret_cast<const char*>(root.data()), static_cast<std::streamsize>(root.size()));
        };
        write("unrelated_name.ted", 2, 4, false);
        write("_mp_space_misleading_land.ted", 1, 4, false);
        write("_mp_space_custom.ted", 2, 4, true);
        write("_mp_space_single.ted", 2, 1, false);
        write("eligible_bad_body.ted", 2, 4, false);
        { std::ofstream file(directory / "art/maps/eligible_bad_body.ted", std::ios::binary | std::ios::app); file.put('x'); }
        write("../../custommaps/loose.ted", 2, 4, true);
        write("../../custommaps/false_header.ted", 2, 6, false);
        write("../../custommaps/_mp_space_custom.ted", 2, 6, true);
        write("../../custommaps/unrelated_name.ted", 2, 6, true);
        write("../../custommaps/land.ted", 1, 4, true);
        // Original MEG-v1 fixture: two authored maps, one shadowed by loose data.
        const std::array<std::string, 2> archive_names{
            "DATA\\CUSTOMMAPS\\ARCHIVED.TED", "DATA\\CUSTOMMAPS\\LOOSE.TED"};
        std::ifstream payload_file(directory / "custommaps/loose.ted", std::ios::binary);
        const std::string payload((std::istreambuf_iterator<char>(payload_file)), std::istreambuf_iterator<char>());
        payload_file.close();
        std::ofstream archive(directory / "maps.meg", std::ios::binary);
        const auto archive_integer = [&](std::uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) archive.put(static_cast<char>((value >> (8U * i)) & 255U));
        };
        archive_integer(2); archive_integer(2);
        std::uint32_t offset = 8 + 40;
        for (const auto& name : archive_names) {
            archive.put(static_cast<char>(name.size())); archive.put(0);
            archive << name;
            offset += 2 + static_cast<std::uint32_t>(name.size());
        }
        for (std::uint32_t index = 0; index < 2; ++index) {
            archive_integer(0); archive_integer(index);
            archive_integer(static_cast<std::uint32_t>(payload.size()));
            archive_integer(offset); archive_integer(index);
            offset += static_cast<std::uint32_t>(payload.size());
        }
        archive << payload << payload;
        archive.close();
        // Different capacity proves the loose winner supplies decoded metadata.
        write("../../custommaps/loose.ted", 2, 8, true);
        // WSS-07b: a zero-byte loose map shadows an archived valid copy of the same name (what a mod does to hide a stock map).
        {
            std::ifstream official_file(directory / "art/maps/unrelated_name.ted", std::ios::binary);
            const std::string valid((std::istreambuf_iterator<char>(official_file)), std::istreambuf_iterator<char>());
            official_file.close();
            std::ofstream shadow_archive(directory / "blank.meg", std::ios::binary);
            const auto shadow_integer = [&](std::uint32_t value) {
                for (unsigned i = 0; i < 4; ++i) shadow_archive.put(static_cast<char>((value >> (8U * i)) & 255U));
            };
            const std::string shadow_name = "DATA\\ART\\MAPS\\BLANKED.TED";
            shadow_integer(1); shadow_integer(1);
            shadow_archive.put(static_cast<char>(shadow_name.size())); shadow_archive.put(0);
            shadow_archive << shadow_name;
            shadow_integer(0); shadow_integer(0); shadow_integer(static_cast<std::uint32_t>(valid.size()));
            shadow_integer(8 + 2 + static_cast<std::uint32_t>(shadow_name.size()) + 20); shadow_integer(0);
            shadow_archive << valid;
            shadow_archive.close();
            std::ofstream(directory / "art/maps/blanked.ted", std::ios::binary).close();
        }
        std::filesystem::create_directories(directory / "xml");
        std::ofstream(directory / "xml/factionfiles.xml")
            << "<Faction_Files><File>factions.xml</File></Faction_Files>";
        std::ofstream(directory / "xml/factions.xml")
            << "<Factions><Faction Name=\"Rebel\"><Is_Playable>Yes</Is_Playable></Faction>"
               "<Faction Name=\"Empire\"><Is_Playable>Yes</Is_Playable></Faction></Factions>";
        const std::string defaults_xml =
            "<MP_Default_Allow_Heroes>no</MP_Default_Allow_Heroes>"
            "<MP_Default_Allow_SuperWeapons>yes</MP_Default_Allow_SuperWeapons>"
            "<MP_Default_Free_Starting_Units>no</MP_Default_Free_Starting_Units>"
            "<MP_Default_Pre_Built_Base>yes</MP_Default_Pre_Built_Base>"
            "<MP_Default_Allow_Random_Events>no</MP_Default_Allow_Random_Events>"
            "<MP_Default_Credits>7000</MP_Default_Credits>"
            "<Min_Skirmish_Credits>2500</Min_Skirmish_Credits>"
            "<Max_Skirmish_Credits>9000</Max_Skirmish_Credits>"
            "<MP_Default_Start_Tech_Level>2</MP_Default_Start_Tech_Level>"
            "<MP_Default_Max_Tech_Level>7</MP_Default_Max_Tech_Level>"
            "<MP_Default_Game_Timer>23</MP_Default_Game_Timer>"
            "<MP_Default_Win_Condition_Int_Param>-4</MP_Default_Win_Condition_Int_Param>"
            "<MP_Default_Win_Condition_Float_Param>2.5</MP_Default_Win_Condition_Float_Param>"
            "<MP_Default_Allow_Auto_Resolve>2</MP_Default_Allow_Auto_Resolve>"
            "<MP_Default_Win_Condition>0</MP_Default_Win_Condition>"
            "<MP_Default_Space_Tactical_Win_Condition>SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED</MP_Default_Space_Tactical_Win_Condition>"
            "<MP_Default_Land_Tactical_Win_Condition>SKIRMISH_ALL_ENEMY_BASE_COMPONENTS_DESTROYED</MP_Default_Land_Tactical_Win_Condition>";
        const auto constants = [&](const std::string& xml) {
            std::ofstream file(directory / "xml/gameconstants.xml");
            file << "<GameConstants>" << xml;
            for (const auto* suffix : {"Eight", "Gray", "Yellow", "Purple", "Cyan", "Orange", "Green", "Red", "Blue"})
                file << "<MP_Color_" << suffix << ">1,2,3</MP_Color_" << suffix << ">";
            file << "<MP_Color_Custom>4,5,6</MP_Color_Custom></GameConstants>";
        };
        constants(defaults_xml);
        std::ofstream(directory / "xml/gameobjectfiles.xml") << "<Game_Object_Files><File>policy.xml</File></Game_Object_Files>";
        std::ofstream(directory / "xml/policy.xml") << "<Objects>"
            "<Container Name=\"Policy_Hero\"><Is_Named_Hero>yes</Is_Named_Hero></Container>"
            "<Container Name=\"Policy_Derived\"><Variant_Of_Existing_Type>Policy_Hero</Variant_Of_Existing_Type></Container>"
            "<HeroUnit Name=\"Policy_Not_Hero\"><Is_Named_Hero>no</Is_Named_Hero></HeroUnit>"
            "<SpaceUnit Name=\"Policy_Owner\"><Abilities SubObjectList=\"Yes\"><Lucky_Shot_Attack_Ability Name=\"Policy_Super\"/></Abilities></SpaceUnit>"
            "<UpgradeObject Name=\"Policy_Super\"><Is_Skirmish_Tactical_Super_Weapon>yes</Is_Skirmish_Tactical_Super_Weapon></UpgradeObject>"
            "</Objects>";
        const eawr::vfs::MountSpec mount{.layer_id = "synthetic-mod", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {{directory / "maps.meg", "synthetic-maps", ""},
                {directory / "blank.meg", "synthetic-blank", ""}}};
        auto filesystem = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
        expect(static_cast<bool>(filesystem), "synthetic map corpus mounts");
        if (filesystem) {
            const eawr::data::Catalog catalog;
            {
                // WSS-07b: the loose zero-byte file wins; the archived copy of the name is never read.
                const auto blanked = filesystem.value().stat("data/art/maps/blanked.ted");
                expect(blanked && blanked.value().size == 0, "WSS-07b: the zero-byte loose map is the effective file of its name");
                const auto bytes = filesystem.value().open("data/art/maps/blanked.ted");
                expect(bytes && bytes.value().empty(), "WSS-07b: opening the name reads zero bytes, not the archived copy");
                const auto header = eawr::assets::load_map_header(std::span<const std::byte>{}, eawr::assets::Source{});
                expect(!header && header.error().message.find("TED is empty (0 bytes)") != std::string::npos,
                    "WSS-07b: an empty map names the empty file, not a missing header");
            }
            auto official = skirmish::setup_maps(filesystem.value(), catalog);
            expect(official && official.value().size() == 1
                && std::all_of(official.value().begin(), official.value().end(), [](const auto& map) {
                    return map.path.ends_with("unrelated_name.ted") && map.name == "unrelated_name" && map.metadata.custom == false;
                }), "WSS-03/06/07: custom-directory official headers do not alter the original official list");
            expect(official && std::none_of(official.value().begin(), official.value().end(), [](const auto& map) {
                return map.path.ends_with("blanked.ted");
            }), "WSS-07b: a blanked map is absent from the list and its archived copy does not come back");
            skirmish::SetupMapQuery custom_query; custom_query.custom = true;
            auto custom = skirmish::setup_maps(filesystem.value(), catalog, custom_query);
            expect(custom && custom.value().size() == 4,
                "WSS-07: custom tab includes art/maps, loose custommaps and MEG custommaps once each; excludes land");
            if (custom) {
                expect(std::any_of(custom.value().begin(), custom.value().end(), [](const auto& map) {
                    return map.path == "data/custommaps/unrelated_name.ted" && map.metadata.capacity == 6U;
                }), "official-directory map with the same stem does not hide a custom-tab map");
                expect(std::count_if(custom.value().begin(), custom.value().end(), [](const auto& map) {
                    return map.path.ends_with("/_mp_space_custom.ted");
                }) == 1 && std::any_of(custom.value().begin(), custom.value().end(), [](const auto& map) {
                    return map.path == "data/art/maps/_mp_space_custom.ted" && map.metadata.capacity == 4U;
                }), "same custom-map stem appears once, with the original directory path and metadata");
                const auto loose = std::find_if(custom.value().begin(), custom.value().end(), [](const auto& map) {
                    return map.path == "data/custommaps/loose.ted";
                });
                expect(loose != custom.value().end() && loose->metadata.capacity == 8U,
                    "loose custom map wins over the same archived path");
                expect(std::any_of(custom.value().begin(), custom.value().end(), [](const auto& map) {
                    return map.path == "data/custommaps/archived.ted";
                }), "archive-only custom map is discovered through the mounted VFS");
            }
            for (const auto* list : {&official, &custom}) {
                expect(*list && std::none_of(list->value().begin(), list->value().end(), [](const auto& map) {
                    return map.path == "data/custommaps/false_header.ted";
                }), "false-header custom-directory map is absent by path from both tabs");
            }
            skirmish::SetupMapQuery all_query; all_query.custom.reset();
            const auto all = skirmish::setup_maps(filesystem.value(), catalog, all_query);
            expect(all && all.value().size() == 5, "shared local/LAN catalogue retains both tab classes with same-stem separation");
            for (const auto& query : {skirmish::SetupMapQuery{}, custom_query, all_query}) {
                const auto eager = setup_map_reference::eager_maps(filesystem.value(), catalog, query);
                expect(static_cast<bool>(eager), "eager synthetic setup reference succeeds");
                for (const unsigned workers : {1U, 2U, 4U, 8U}) {
                    const auto parallel = skirmish::setup_maps(filesystem.value(), catalog, query, workers);
                    if (parallel) {
                        auto stock = parallel.value();
                        std::erase_if(stock, [](const auto& map) { return !map.path.starts_with("data/art/maps/"); });
                        expect(eager && setup_map_reference::bytes(eager.value()) == setup_map_reference::bytes(stock),
                            "original directory map bytes and diagnostics equal frozen eager reference at every worker count");
                    }
                    const auto& expected = !query.custom ? all : (query.custom == true ? custom : official);
                    expect(expected && parallel && setup_map_reference::bytes(expected.value()) == setup_map_reference::bytes(parallel.value()),
                        "combined map catalogue is identical on 1/2/4/8 workers");
                }
            }
            auto shared_fs = std::make_shared<const eawr::vfs::Vfs>(std::move(filesystem).value());
            auto shared_catalog = std::make_shared<const eawr::data::Catalog>();
            skirmish::SetupMapCache cache;
            expect(static_cast<bool>(cache.load(shared_fs, shared_catalog, {})), "setup cache builds loaded snapshot");
            const auto* cached = cache.find(*shared_fs, *shared_catalog, {});
            const auto shown = skirmish::setup_domain_maps(*shared_fs, *shared_catalog, {}, skirmish::land_skirmish_enabled);
            expect(cached && shown && setup_map_reference::bytes(*cached) == setup_map_reference::bytes(shown.value()), "setup and lobby share identical map bytes");
            expect(!cache.find(*shared_fs, *shared_catalog, custom_query), "cache rejects different map query");
            auto remounted = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            expect(remounted && !cache.find(remounted.value(), *shared_catalog, {}), "cache rejects remounted effective content");
            const eawr::data::Catalog replacement_catalog;
            expect(!cache.find(*shared_fs, replacement_catalog, {}), "cache rejects replacement catalog");
            write("nested/hidden.ted", 2, 4, false);
            write("../../custommaps/nested/hidden.ted", 2, 4, true);
            // Keep the rest of this existing corpus on its original mounted view.
            filesystem = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            const auto nested_list = skirmish::setup_maps(filesystem.value(), catalog, all_query);
            expect(nested_list && nested_list.value().size() == 5
                && std::none_of(nested_list.value().begin(), nested_list.value().end(), [](const auto& map) {
                    return map.path.find("/nested/") != std::string::npos;
                }), "root-only discovery hides nested maps in both directories");
            const auto defaults = skirmish::read_match_defaults(filesystem.value());
            expect(defaults && !defaults.value().allow_heroes && !defaults.value().free_starting_units
                && defaults.value().allow_superweapons && defaults.value().pre_built_base
                && defaults.value().credits == whole(7000) && defaults.value().game_timer == 23
                && defaults.value().start_tech == 2 && defaults.value().max_tech == 7 && defaults.value().win_integer == -4
                && defaults.value().win_float == Fixed::from_raw(Fixed::scale * 5 / 2) && defaults.value().auto_resolve == 2,
                "WSS-22: complete copied defaults come from authored data, including hidden fields");
            const auto bounds = skirmish::read_credits_bounds(filesystem.value());
            expect(bounds && bounds.value().minimum == 2500 && bounds.value().maximum == 9000,
                "WSS-25: the credits slider bounds come from the authored constants");
            const auto palette = skirmish::read_lobby_colours(filesystem.value());
            expect(palette && palette.value().size() == 9 && palette.value()[0].constant == "MP_Color_Blue"
                && palette.value()[4].constant == "MP_Color_Cyan" && palette.value()[8].constant == "MP_Color_Eight",
                "WSS-20: selector palette is stable across XML order and ignores extra mod colours");
            auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
            expect(static_cast<bool>(loaded), "synthetic inherited policy catalog loads");
            if (loaded) {
                const auto inspected_maps = skirmish::setup_maps(filesystem.value(), loaded.value().catalog);
                expect(inspected_maps && !inspected_maps.value().empty(),
                    "map listing reads land victory constants without unit tables");
                skirmish::FixtureOptions custom_start;
                custom_start.map = "data/custommaps/loose.ted";
                const auto custom_fixture = skirmish::fixture_from_options(custom_start, filesystem.value(), loaded.value().catalog);
                expect(static_cast<bool>(custom_fixture),
                    "custom-directory fixture reaches authored start validation instead of rejecting its logical path");
                if (custom_fixture) {
                    const eawr::units::UnitTables empty_tables;
                    const auto legacy_inputs = skirmish::read_start_inputs(custom_fixture.value(), filesystem.value(),
                        loaded.value().catalog, empty_tables);
                    expect(legacy_inputs && !legacy_inputs.value().new_markers,
                        "WSS-54: the legacy header survives mounted map loading into start inputs");
                }
                custom_start.map = "data/custommaps/land.ted";
                const auto custom_land = skirmish::fixture_from_options(custom_start, filesystem.value(), loaded.value().catalog);
                expect(!custom_land && custom_land.error().message == "skirmish map must be a space map",
                    "custom-directory fixture still rejects an authored land map");
                const auto placed_land = skirmish::placed_fixture("data/custommaps/land.ted", {}, 0,
                    filesystem.value(), loaded.value().catalog);
                expect(!placed_land && placed_land.error().message == "demo map must be a space map",
                    "placed fixture shares custom-directory path admission and battle-kind validation");
                for (const auto* path : {"data/other/loose.ted", "data/art/maps/nested/hidden.ted",
                    "data/custommaps/nested/hidden.ted", "data/custommaps/../loose.ted", "/data/custommaps/loose.ted",
                    "C:/data/custommaps/loose.ted", "data/custommaps/loose.xml", "data/custommaps/nested\\loose.ted"}) {
                    custom_start.map = path;
                    const auto invalid = skirmish::fixture_from_options(custom_start, filesystem.value(), loaded.value().catalog);
                    expect(!invalid && invalid.error().message.starts_with("skirmish map must be a logical"),
                        "custom-directory support retains directory, extension and traversal guards");
                    const auto invalid_placed = skirmish::placed_fixture(path, {}, 0, filesystem.value(), loaded.value().catalog);
                    expect(!invalid_placed && invalid_placed.error().message.starts_with("demo map must be a logical"),
                        "placed custom-directory fixtures retain the same path guards");
                }
                skirmish::FixtureOptions land;
                land.map = "data/art/maps/_mp_space_misleading_land.ted";
                auto land_fixture = skirmish::fixture_from_options(land, filesystem.value(), loaded.value().catalog);
                expect(!land_fixture && land_fixture.error().message == "skirmish map must be a space map",
                    "explicit CLI map path rejects an authored land map with a clear diagnostic");
                skirmish::Fixture fixture; fixture.map = "data/art/maps/unrelated_name.ted";
                eawr::units::UnitTables empty_tables;
                std::vector<eawr::data::tag_trace::Entry> policy_trace;
                {
                    eawr::data::tag_trace::Recording recording;
                    for (int run = 0; run < 2; ++run) {
                        auto policy = skirmish::read_start_inputs(fixture, filesystem.value(), loaded.value().catalog, empty_tables);
                        expect(policy && std::binary_search(policy.value().named_heroes.begin(), policy.value().named_heroes.end(), skirmish::type_id("Policy_Derived"))
                            && !std::binary_search(policy.value().named_heroes.begin(), policy.value().named_heroes.end(), skirmish::type_id("Policy_Not_Hero"))
                            && policy.value().superweapons == std::vector<tactical::TypeId>{skirmish::type_id("Policy_Super")},
                            "WSS-29/30: traced purchase policy preserves inherited flags and explicit false, including cached resolves");
                    }
                    policy_trace = recording.finish();
                }
                expect(std::none_of(policy_trace.begin(), policy_trace.end(), [](const auto& entry) {
                    return entry.kind == eawr::data::tag_trace::Kind::object && entry.logical_path == "data/xml/policy.xml";
                }), "purchase policy: catalog-only candidates do not become full scene trace roots");
                for (const auto flag : {"Is_Named_Hero", "Is_Skirmish_Tactical_Super_Weapon"}) {
                    expect(std::any_of(policy_trace.begin(), policy_trace.end(), [&](const auto& entry) {
                        return entry.kind == eawr::data::tag_trace::Kind::used && entry.element == flag;
                    }), "purchase policy: the actual hero and superweapon flag reads remain traced");
                }
            }
            constants("<MP_Default_Space_Tactical_Win_Condition>SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED"
                "</MP_Default_Space_Tactical_Win_Condition>");
            auto omitted = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            const auto kept = skirmish::read_match_defaults(omitted.value());
            expect(kept && kept.value().allow_heroes && kept.value().allow_random_events
                    && kept.value().start_tech == 0 && kept.value().credits == eawr::sim::math::Fixed{}
                    && kept.value().win_condition == "0",
                "omitted match default constants keep the code defaults");
            // #8608: odd values never refuse the start (AU-80..82, LSL-P1/P2).
            constants("<MP_Default_Allow_Heroes>Tes</MP_Default_Allow_Heroes>"
                "<MP_Default_Allow_Random_Events>maybe</MP_Default_Allow_Random_Events>"
                "<MP_Default_Credits>10000 cr</MP_Default_Credits><MP_Default_Start_Tech_Level> </MP_Default_Start_Tech_Level>"
                "<MP_Default_Max_Tech_Level>4.5</MP_Default_Max_Tech_Level>"
                "<MP_Default_Win_Condition_Float_Param>0.8f</MP_Default_Win_Condition_Float_Param>"
                "<MP_Default_Game_Timer>TBD</MP_Default_Game_Timer><MP_Default_Win_Condition>TBD</MP_Default_Win_Condition>"
                "<MP_Default_Space_Tactical_Win_Condition>SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED"
                "</MP_Default_Space_Tactical_Win_Condition>");
            auto odd_fs = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            const auto odd = skirmish::read_match_defaults(odd_fs.value());
            expect(odd && odd.value().allow_heroes && !odd.value().allow_random_events
                    && odd.value().credits == whole(10000) && odd.value().start_tech == 0 && odd.value().max_tech == 4
                    && odd.value().win_float == eawr::data::retail::float_value("0.8").value().value
                    && odd.value().game_timer == 0 && odd.value().win_condition == "0",
                "#8608: odd match default values read as the original reads them");
            constants("<MP_Default_Allow_Heroes>maybe</MP_Default_Allow_Heroes>");
            auto invalid = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            expect(invalid && !skirmish::read_match_defaults(invalid.value()), "malformed or incomplete match defaults reject deterministically");
            expect(invalid && !skirmish::read_credits_bounds(invalid.value()), "WSS-25: missing slider bounds reject deterministically");
            constants("<Min_Skirmish_Credits>8000</Min_Skirmish_Credits><Max_Skirmish_Credits>2000</Max_Skirmish_Credits>");
            auto inverted = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
            expect(inverted && !skirmish::read_credits_bounds(inverted.value()), "WSS-25: an inverted slider range is rejected");
        }
        std::filesystem::remove_all(directory);
    }
    // WSS-12/13: the dropdown is the catalog's playable factions in data order, whatever any map offers.
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-setup-factions-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        setup_map_golden::write_team_corpus(directory);
        std::ofstream(directory / "xml/factionfiles.xml")
            << "<Faction_Files><File>factions.xml</File><File>factions_more.xml</File></Faction_Files>";
        std::ofstream(directory / "xml/factions.xml")
            << "<Factions>"
               "<Faction Name=\"Rebel\"><Is_Playable>Yes</Is_Playable><Text_ID>TEXT_REBEL</Text_ID></Faction>"
               "<Faction Name=\"Empire\"><Is_Playable>Yes</Is_Playable><Multiplayer_Map_Preview_Icon></Multiplayer_Map_Preview_Icon></Faction>"
               "<Faction Name=\"Pirates\"><Is_Playable>No</Is_Playable><Create_Player_In_Multiplayer_Games>Yes</Create_Player_In_Multiplayer_Games></Faction>"
               "<Faction Name=\"Unmarked\"></Faction>"
               "<Faction Name=\"Alpha_Fleet\"><Is_Playable>Yes</Is_Playable><Text_ID>TEXT_ALPHA</Text_ID>"
               "<Multiplayer_Map_Preview_Icon>  CUSTOM_ALPHA.TGA  </Multiplayer_Map_Preview_Icon>"
               "<Is_Debug_Switchable_To>No</Is_Debug_Switchable_To></Faction>"
               "<Faction Name=\"Derived_Fleet\"><Variant_Of_Existing_Type>Alpha_Fleet</Variant_Of_Existing_Type></Faction>"
               "<Faction Name=\"Bare_Fleet\"><Is_Playable>No</Is_Playable></Faction>"
               "</Factions>";
        // The first Bare_Fleet definition decides despite the later duplicate.
        std::ofstream(directory / "xml/factions_more.xml")
            << "<Factions>"
               "<Faction Name=\"Bare_Fleet\"><Is_Playable>Yes</Is_Playable></Faction>"
               "<Faction Name=\"Zed_Fleet\"><Is_Playable>Yes</Is_Playable>"
               "<Variant_Of_Existing_Type>Alpha_Fleet</Variant_Of_Existing_Type>"
               "<Text_ID></Text_ID>"
               "<Multiplayer_Map_Preview_Icon>CUSTOM_ZED.TGA</Multiplayer_Map_Preview_Icon></Faction>"
               "<Faction Name=\"Minor_Neutral\"><Is_Playable>Yes</Is_Playable><Is_Neutral>Yes</Is_Neutral></Faction>"
               "</Factions>";
        const eawr::vfs::MountSpec mount{.layer_id = "synthetic-factions", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {}};
        auto filesystem = eawr::vfs::Vfs::mount(std::span<const eawr::vfs::MountSpec>(&mount, 1));
        auto loaded = filesystem ? eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc)
                                 : eawr::core::Result<eawr::data::LoadResult>::failure(filesystem.error());
        expect(static_cast<bool>(loaded), "synthetic faction catalog loads");
        if (loaded) {
            const auto factions = skirmish::setup_factions(loaded.value().catalog);
            std::vector<std::string> names;
            for (const auto& faction : factions) names.push_back(faction.name);
            expect(names == std::vector<std::string>{"Rebel", "Empire", "Alpha_Fleet", "Derived_Fleet", "Zed_Fleet", "Minor_Neutral"},
                "WSS-12/13: playable catalog factions in data order, with no name list, count limit or debug-switch gate;"
                " start and admission still see a neutral playable faction (#7842 changes the list only)");
            expect(factions.size() == 6 && factions.back().neutral && !factions.front().neutral,
                "#7842: setup_factions records Is_Neutral without dropping the faction");
            const std::vector<std::string> listed_names{"Rebel", "Empire", "Alpha_Fleet", "Derived_Fleet", "Zed_Fleet"};
            {
                // #7842: the list a map can start (owner-approved deviation from the unfiltered WSS-13 list).
                const auto offered = [&](const skirmish::SetupMap* map) {
                    std::vector<std::string> out;
                    for (const auto& entry : skirmish::setup_factions_for_map(factions, map)) out.push_back(entry.name);
                    return out;
                };
                skirmish::SetupMap marker_map;
                marker_map.metadata.new_markers = true;
                marker_map.teams = {{0, {"Rebel", "Zed_Fleet"}, std::nullopt}, {1, {"empire", "Rebel"}, std::nullopt}};
                expect(offered(&marker_map) == std::vector<std::string>{"Rebel", "Empire", "Zed_Fleet"},
                    "#7842: a marker map lists the union of its teams' station candidates, case-insensitively, in catalog order");
                skirmish::SetupMap legacy_map;
                legacy_map.metadata.new_markers = false;
                for (std::uint32_t team = 0; team < 2; ++team) {
                    legacy_map.teams.push_back({team, {}, std::nullopt});
                    for (const auto& entry : factions) legacy_map.teams.back().factions.push_back(entry.name);
                }
                expect(offered(&legacy_map) == listed_names,
                    "#7842: a map that offers every faction to both teams lists them all, but never a neutral one");
                expect(offered(nullptr) == listed_names, "#7842: with no map every playable, non-neutral faction is listed");
                skirmish::SetupMap refused_map;
                refused_map.unavailable = "This map has fewer than two supported station teams.";
                expect(offered(&refused_map) == listed_names, "#7842: a map that lists no faction leaves the full list, never an empty combo");
                std::vector<skirmish::SetupFaction> listed = skirmish::setup_factions_for_map(factions, &marker_map);
                expect(skirmish::keep_listed_faction(listed, "Zed_Fleet", 0) == 2
                    && skirmish::keep_listed_faction(listed, "ZED_FLEET", 0) == 2,
                    "#7842: a row keeps its faction when the new list still has it (case-insensitive)");
                expect(skirmish::keep_listed_faction(listed, "Alpha_Fleet", 1) == 1
                    && skirmish::keep_listed_faction(listed, "", 0) == 0
                    && skirmish::keep_listed_faction(listed, "Alpha_Fleet", 9) == 2,
                    "#7842: a faction no longer listed falls back to the row default, clamped into the list");
                expect(skirmish::keep_listed_faction(std::span<const skirmish::SetupFaction>{}, "Rebel", 0) == -1, "#7842: an empty list selects nothing");
            }
            expect(factions.size() == 6 && factions[0].text_id == "TEXT_REBEL" && factions[1].text_id.empty()
                && factions[2].text_id == "TEXT_ALPHA" && factions[3].text_id == "TEXT_ALPHA",
                "WSS-12: captions come from the resolved Text_ID, inherited when a variant omits it");
            expect(factions.size() == 6 && factions[0].preview_icon.empty() && factions[1].preview_icon.empty()
                && factions[2].preview_icon == "CUSTOM_ALPHA.TGA" && factions[3].preview_icon == "CUSTOM_ALPHA.TGA"
                && factions[4].preview_icon == "CUSTOM_ZED.TGA",
                "WSS-63: authored preview atlas names are trimmed, inherited and overridden; absent/empty stays empty");
            for (const auto& translated : {std::u16string(u"Republic"), std::u16string(u"Alliance")}) {
                eawr::data::ui::TextDatabase database;
                database.entries.push_back({eawr::data::ui::text_key_crc("TEXT_REBEL"), "TEXT_REBEL", translated});
                database.crc_order.push_back(0);
                eawr::data::ui::TextLookup lookup(database);
                const auto& catalog = loaded.value().catalog;
                expect(eawr::presentation::ui::faction_display_name(catalog, &lookup, "Rebel")
                    == eawr::data::ui::to_utf8(translated), "faction caption uses the active chain's text");
                expect(eawr::presentation::ui::faction_display_name(catalog, &lookup, "Empire") == "Empire",
                    "missing faction Text_ID retains the faction identity");
                expect(eawr::presentation::ui::faction_display_name(catalog, &lookup, "Derived_Fleet") == "Derived_Fleet",
                    "a Text_ID missing from the database falls back to the faction identity");
                expect(eawr::presentation::ui::faction_display_name(catalog, nullptr, "Rebel") == "Rebel",
                    "no text database falls back to the faction identity, not the Text_ID key");
            }
            for (const auto& blank : {std::u16string{}, std::u16string(u" \t\r\n")}) {
                eawr::data::ui::TextDatabase database;
                database.entries.push_back({eawr::data::ui::text_key_crc("TEXT_REBEL"), "TEXT_REBEL", blank});
                database.crc_order.push_back(0);
                eawr::data::ui::TextLookup lookup(database);
                expect(eawr::presentation::ui::faction_display_name(loaded.value().catalog, &lookup, "Rebel") == "Rebel",
                    "blank resolved faction caption falls back to the faction identity");
            }
            skirmish::FixtureOptions selection;
            selection.map = "data/art/maps/team_contract.ted";
            selection.slots = skirmish::m2_fixture().slots;
            selection.slots->front().faction = "Derived_Fleet";
            const auto inherited = skirmish::fixture_from_options(selection, filesystem.value(), loaded.value().catalog);
            expect(static_cast<bool>(inherited),
                "a faction offered through an inherited playable flag is admitted to a match");
            if (inherited) {
                const eawr::units::UnitTables empty_tables;
                const auto inputs = skirmish::read_start_inputs(inherited.value(), filesystem.value(),
                    loaded.value().catalog, empty_tables);
                expect(static_cast<bool>(inputs), "inherited faction reaches startup census");
                if (inputs) {
                    const auto derived = std::find_if(inputs.value().factions.begin(), inputs.value().factions.end(),
                        [](const auto& item) { return item.name == "Derived_Fleet"; });
                    const auto pirates = std::find_if(inputs.value().factions.begin(), inputs.value().factions.end(),
                        [](const auto& item) { return item.name == "Pirates"; });
                    expect(derived != inputs.value().factions.end() && derived->playable,
                        "startup census retains the inherited playable flag");
                    expect(pirates != inputs.value().factions.end() && !pirates->playable && pirates->multiplayer_player,
                        "startup census retains nonplayable multiplayer owners");
                }
            }
            selection.slots->front().faction = "Unmarked";
            expect(!skirmish::fixture_from_options(selection, filesystem.value(), loaded.value().catalog),
                "a faction without a playable flag is not admitted to a selectable seat");
            {
                // Stock names stay right: with the text the stock game ships, the online/LAN list shows exactly what
                // single-player setup shows (its Text_ID text), and the identities behind the list do not change.
                eawr::data::ui::TextDatabase database;
                database.entries.push_back({eawr::data::ui::text_key_crc("TEXT_REBEL"), "TEXT_REBEL", u"Rebel Alliance"});
                database.entries.push_back({eawr::data::ui::text_key_crc("TEXT_ALPHA"), "TEXT_ALPHA", u"Alpha Fleet"});
                database.crc_order = database.entries[0].crc < database.entries[1].crc
                    ? std::vector<std::uint32_t>{0, 1} : std::vector<std::uint32_t>{1, 0};
                eawr::data::ui::TextLookup lookup(database);
                std::vector<std::string> captions;
                for (const auto& entry : factions) {
                    const auto caption = eawr::presentation::ui::faction_display_name(loaded.value().catalog, &lookup, entry.name);
                    captions.push_back(caption);
                    if (!entry.text_id.empty())
                        expect(caption == eawr::data::ui::to_utf8(lookup.text(entry.text_id)),
                            "stock list caption equals the single-player setup caption");
                }
                expect(captions == std::vector<std::string>{"Rebel Alliance", "Empire", "Alpha Fleet", "Alpha Fleet", "Zed_Fleet", "Minor_Neutral"},
                    "stock names stay right: a faction without text keeps its identity, the rest show their text");
                expect(names == std::vector<std::string>{"Rebel", "Empire", "Alpha_Fleet", "Derived_Fleet", "Zed_Fleet", "Minor_Neutral"},
                    "faction identities behind the list are unchanged");
            }
            // WSS-LAN: host and peers key the roster on the catalog ordinals of scene::faction_order.
            const auto ordinals = eawr::scene::faction_order(loaded.value().catalog);
            std::size_t previous{};
            bool ordered = true;
            for (const auto& name : names) {
                const auto at = std::find(ordinals.begin(), ordinals.end(), name);
                ordered = ordered && at != ordinals.end() && static_cast<std::size_t>(at - ordinals.begin()) >= previous;
                if (at != ordinals.end()) previous = static_cast<std::size_t>(at - ordinals.begin());
            }
            expect(ordered && ordinals.size() > names.size(), "every dropdown entry keeps its catalog ordinal, in the same order");
        }
        std::filesystem::remove_all(directory);
    }
    // WSS-13: the setup combo lists EVERY playable faction in effective load order, however many there are
    // (the retail popup shows five rows at once; the list behind them is not cut), and a mod layer that
    // replaces the faction file re-orders them.
    {
        const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto directory = std::filesystem::temp_directory_path() / ("eawr-setup-many-" + stamp);
        const auto overlay = std::filesystem::temp_directory_path() / ("eawr-setup-many-overlay-" + stamp);
        setup_map_golden::write_team_corpus(directory);
        std::filesystem::create_directories(overlay / "xml");
        const auto write_factions = [](const std::filesystem::path& file, const std::vector<std::string>& names) {
            std::ofstream out(file);
            out << "<Factions>";
            for (const auto& name : names) out << "<Faction Name=\"" << name << "\"><Is_Playable>Yes</Is_Playable></Faction>";
            out << "<Faction Name=\"Pirates\"><Is_Playable>No</Is_Playable></Faction></Factions>";
        };
        std::ofstream(directory / "xml/factionfiles.xml") << "<Faction_Files><File>factions.xml</File></Faction_Files>";
        const std::vector<std::string> base_order{"Rebel", "Empire", "Underworld", "Cis", "Republic", "Dummy_1", "Sith"};
        const std::vector<std::string> mod_order{"Sith", "Rebel", "Empire", "Underworld", "Cis", "Republic", "Dummy_1"};
        write_factions(directory / "xml/factions.xml", base_order);
        write_factions(overlay / "xml/factions.xml", mod_order);
        const auto check = [&](const std::vector<eawr::vfs::MountSpec>& mounts, const std::vector<std::string>& expected,
                               const std::string& label) {
            auto filesystem = eawr::vfs::Vfs::mount(mounts);
            auto loaded = filesystem ? eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc)
                                     : eawr::core::Result<eawr::data::LoadResult>::failure(filesystem.error());
            expect(static_cast<bool>(loaded), label + ": synthetic seven-faction catalog loads");
            if (!loaded) return;
            std::vector<std::string> names;
            for (const auto& entry : skirmish::setup_factions(loaded.value().catalog)) names.push_back(entry.name);
            expect(names == expected, label + ": all seven playable factions are offered, in effective load order");
            skirmish::FixtureOptions selection;
            selection.map = "data/art/maps/team_contract.ted";
            selection.slots = skirmish::m2_fixture().slots;
            selection.slots->front().faction = expected.back();
            expect(static_cast<bool>(skirmish::fixture_from_options(selection, filesystem.value(), loaded.value().catalog)),
                label + ": the seventh playable faction is admitted as a side");
        };
        const eawr::vfs::MountSpec base{.layer_id = "many-base", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {}};
        const eawr::vfs::MountSpec mod{.layer_id = "many-mod", .data_root = overlay,
            .loose_logical_prefix = "data", .active_archives = {}};
        check({base}, base_order, "base order");
        check({mod, base}, mod_order, "mod override re-orders");
        std::filesystem::remove_all(directory);
        std::filesystem::remove_all(overlay);
    }
    // K-02, K-03 (#1705): a mod without Rebel and Empire that ships its own _mp_space_coruscant.ted. The list judges a
    // map by its own content, and a start that names the map takes the mod's bytes and records their hash.
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-setup-mod-factions-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        setup_map_golden::write_team_corpus(directory);
        const auto stock_named = directory / "art/maps/_mp_space_coruscant.ted";
        std::filesystem::copy_file(directory / "art/maps/team_contract.ted", stock_named);
        std::ofstream(directory / "xml/factions.xml") << "<Factions>"
            "<Faction Name=\"Republic\"><Is_Playable>yes</Is_Playable></Faction>"
            "<Faction Name=\"Separatists\"><Is_Playable>yes</Is_Playable></Faction></Factions>";
        {
            std::ofstream objects(directory / "xml/markers.xml");
            objects << "<Objects>";
            for (const auto name : {"Team_00_Space_Station", "Team_01_Space_Station", "Team_00_Spawn_Point_Marker", "Team_01_Spawn_Point_Marker"})
                objects << "<Marker Name=\"" << name << "\"><Is_Marker>yes</Is_Marker>"
                    "<Marker_For_Specific_Object_Type>Fixture_Republic,Fixture_Separatists</Marker_For_Specific_Object_Type></Marker>";
            objects << "<StarBase Name=\"Fixture_Republic\"><Affiliation>Republic</Affiliation></StarBase>"
                "<StarBase Name=\"Fixture_Separatists\"><Affiliation>Separatists</Affiliation></StarBase></Objects>";
        }
        const eawr::vfs::MountSpec mount{.layer_id = "mod-factions", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {}};
        auto filesystem = eawr::vfs::Vfs::mount(std::span(&mount, 1));
        auto loaded = filesystem ? eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc)
                                 : eawr::core::Result<eawr::data::LoadResult>::failure(filesystem.error());
        expect(static_cast<bool>(loaded), "the catalog without Rebel and Empire loads");
        if (loaded) {
            const auto& catalog = loaded.value().catalog;
            const auto maps = skirmish::setup_maps(filesystem.value(), catalog);
            expect(maps && maps.value().size() == 2 && std::all_of(maps.value().begin(), maps.value().end(), [](const auto& map) {
                return map.unavailable.empty() && map.teams.size() == 2
                    && map.teams[0].factions == std::vector<std::string>{"Republic", "Separatists"};
            }), "K-02: every map stays available with the mod's own factions, the replaced Coruscant map included");
            skirmish::FixtureOptions selection;
            selection.map = skirmish::m2_fixture().map;
            selection.slots = std::vector<skirmish::LobbySlot>{{1, "Republic", 0, true, {}}, {2, "Separatists", 1, false, {}}};
            const auto started = skirmish::fixture_from_options(selection, filesystem.value(), catalog);
            const auto bytes = filesystem.value().open(skirmish::m2_fixture().map);
            expect(started && bytes && started.value().map_sha256 != skirmish::m2_fixture().map_sha256
                && started.value().map_sha256 == eawr::core::sha256_hex(std::span(
                    reinterpret_cast<const std::uint8_t*>(bytes.value().data()), bytes.value().size())),
                "K-03: a start that names the replaced Coruscant map records the effective file's hash");
            // The battle's save and replay reopen it with the recorded seats, not with the default Rebel and Empire ones.
            if (started) {
                skirmish::SkirmishStart recorded_start;
                recorded_start.map = started.value().map;
                recorded_start.map_sha256 = started.value().map_sha256;
                for (const auto& slot : started.value().slots) {
                    eawr::sim::tactical::Player player;
                    player.flags = eawr::sim::tactical::player_flag_commandable;
                    player.player_id = slot.slot;
                    player.team_id = slot.team;
                    player.faction_id = eawr::battle::faction_id(slot.faction);
                    recorded_start.setup.players.push_back(player);
                }
                auto recording = skirmish::recording_setup(started.value(), recorded_start);
                const auto options = skirmish::recorded_fixture_options(recording, recording.skirmish->map, catalog);
                const auto reopened = skirmish::fixture_from_options(options, filesystem.value(), catalog);
                expect(reopened && reopened.value().slots == started.value().slots
                    && reopened.value().map_sha256 == started.value().map_sha256,
                    "a recorded battle of a mod without Rebel and Empire reopens with its own seats");
                recording.skirmish->campaign_origin = true;
                expect(!skirmish::recorded_fixture_options(recording, recording.skirmish->map, catalog).slots,
                    "a campaign battle's recording keeps the default seats");
                recording.skirmish->campaign_origin = false;
                recording.players.front().faction_id = eawr::battle::faction_id("Rebel");
                expect(!skirmish::recorded_fixture_options(recording, recording.skirmish->map, catalog).slots,
                    "a recorded faction the catalog lacks keeps the default seats");
            }
            selection.map.reset();
            const auto pinned = skirmish::fixture_from_options(selection, filesystem.value(), catalog);
            expect(!pinned && pinned.error().message == "pinned M2 map SHA-256 differs",
                "the default fixture, which names no map, stays pinned to the stock bytes");
            selection.map = skirmish::m2_fixture().map;
            selection.slots->front().faction = "Rebel";
            expect(!skirmish::fixture_from_options(selection, filesystem.value(), catalog),
                "a faction the mod lacks is still refused at Start");
        }
        std::filesystem::remove_all(directory);
    }
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-playable-candidates-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        setup_map_golden::write_playable_candidate_corpus(directory);
        const eawr::vfs::MountSpec mount{.layer_id = "playable-candidates", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {}};
        auto filesystem = eawr::vfs::Vfs::mount(std::span(&mount, 1));
        expect(static_cast<bool>(filesystem), "playable station candidate corpus mounts");
        if (filesystem) {
            auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
            expect(static_cast<bool>(loaded), "playable station candidate catalog loads");
            if (loaded) {
                const auto maps = skirmish::setup_maps(filesystem.value(), loaded.value().catalog);
                expect(maps && maps.value().size() == 1 && maps.value().front().unavailable.empty(),
                    "mixed-case and non-playable station affiliations leave a supported map");
                if (maps && maps.value().size() == 1) {
                    const auto& map = maps.value().front();
                    expect(map.teams.size() == 2 && std::all_of(map.teams.begin(), map.teams.end(), [](const auto& team) {
                        return team.factions == std::vector<std::string>{"Rebel", "Empire", "Additional_Fleet"};
                    }), "station candidates are canonical playable names, excluding non-playable and non-faction tokens");
                    skirmish::SetupSelection pick; pick.map = map.path;
                    pick.slots.front().faction = "additional_fleet";
                    expect(static_cast<bool>(skirmish::setup_options(pick, maps.value())),
                        "authored mod faction starts case-insensitively after catalog filtering");
                    for (const auto* invalid : {"Pirates", "Not_A_Faction"}) {
                        pick.slots.front().faction = invalid;
                        const auto refused = skirmish::setup_options(pick, maps.value());
                        expect(!refused && refused.error().message.starts_with("Project limit:")
                            && refused.error().message.find(invalid) != std::string::npos,
                            "a station affiliation outside the playable catalog cannot bypass local Start validation");
                    }
                }
            }
        }
        std::filesystem::remove_all(directory);
    }
    // GA-20: a battle's setup holds the effective Tech_Level of every registered type, projectiles included.
    {
        const auto directory = std::filesystem::temp_directory_path()
            / ("eawr-tech-levels-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        setup_map_golden::write_team_corpus(directory);
        std::ofstream(directory / "xml/gameobjectfiles.xml")
            << "<Game_Object_Files><File>markers.xml</File><File>levels.xml</File></Game_Object_Files>";
        std::ofstream(directory / "xml/levels.xml") << "<Objects>"
            "<Projectile Name=\"Bolt_Untagged\"><Projectile_Damage>1</Projectile_Damage></Projectile>"
            "<Projectile Name=\"Bolt_Authored\"><Tech_Level> 3 </Tech_Level></Projectile>"
            "<Projectile Name=\"Bolt_Inherits\"><Variant_Of_Existing_Type>bolt_authored</Variant_Of_Existing_Type></Projectile>"
            "<Projectile Name=\"Bolt_Own\"><Variant_Of_Existing_Type>Bolt_Authored</Variant_Of_Existing_Type><Tech_Level>-1</Tech_Level></Projectile>"
            "<Projectile Name=\"Bolt_Placeholder\"><Variant_Of_Existing_Type>Bolt_Authored</Variant_Of_Existing_Type><Tech_Level></Tech_Level></Projectile>"
            "<SpaceProp Name=\"Prop_Authored\"><Tech_Level>2</Tech_Level></SpaceProp>"
            "<SpaceProp Name=\"SYNTH_QLU1MOI5PTT3\"><Tech_Level>4</Tech_Level></SpaceProp>"
            "<SpaceProp Name=\"SYNTH_OIVRHNPFF4K4\"><Tech_Level>0</Tech_Level></SpaceProp>"
            "</Objects>";
        const eawr::vfs::MountSpec mount{.layer_id = "tech-levels", .data_root = directory,
            .loose_logical_prefix = "data", .active_archives = {}};
        auto filesystem = eawr::vfs::Vfs::mount(std::span(&mount, 1));
        expect(static_cast<bool>(filesystem), "GA-20: the tech level corpus mounts");
        if (filesystem) {
            auto loaded = eawr::data::load_catalog(filesystem.value(), eawr::data::Profile::foc);
            expect(static_cast<bool>(loaded), "GA-20: the tech level catalog loads");
            skirmish::Fixture fixture;
            fixture.map = "data/art/maps/team_contract.ted";
            const eawr::units::UnitTables tables;
            const auto level = [](const skirmish::StartInputs& inputs, const std::string_view type) -> std::optional<std::int32_t> {
                if (!inputs.catalog_tech_levels) return std::nullopt;
                for (const auto& [id, value] : *inputs.catalog_tech_levels) if (id == skirmish::type_id(type)) return value;
                return std::nullopt;
            };
            if (loaded) {
                const auto inputs = skirmish::read_start_inputs(fixture, filesystem.value(), loaded.value().catalog, tables);
                expect(static_cast<bool>(inputs), "GA-20: the start inputs read");
                if (inputs) {
                    for (const auto& [type, expected] : {std::pair{"Bolt_Untagged", 0}, {"Bolt_Authored", 3}, {"Bolt_Inherits", 3},
                            {"Bolt_Own", -1}, {"Bolt_Placeholder", 3}, {"Prop_Authored", 2}, {"Fixture_Rebel", 0}})
                        expect(level(inputs.value(), type) == expected, "GA-20: a registered type holds its effective Tech_Level");
                    expect(!level(inputs.value(), "Not_Registered"), "GA-20: an unknown type has no level");
                    const auto& levels = *inputs.value().catalog_tech_levels;
                    expect(std::adjacent_find(levels.begin(), levels.end(), [](const auto& left, const auto& right) {
                        return left.first >= right.first; }) == levels.end(), "GA-20: one level per type id, sorted by id");
                    const auto shared = skirmish::type_id("SYNTH_QLU1MOI5PTT3");
                    expect(shared == skirmish::type_id("SYNTH_OIVRHNPFF4K4"), "AG-12: the two names share a type id");
                    expect(level(inputs.value(), "SYNTH_QLU1MOI5PTT3") == 4, "GA-20: a shared id answers for the first placement candidate");
                    // The unit the battle's tables select for the id answers instead, whichever name the catalog lists first.
                    const auto battle_level = [&](const std::initializer_list<const char*> units) -> std::optional<std::int32_t> {
                        eawr::units::UnitTables selected;
                        for (const char* name : units) {
                            eawr::units::UnitType unit;
                            unit.id = name;
                            unit.table_order = selected.units.size();
                            selected.units.push_back(std::move(unit));
                        }
                        std::reverse(selected.units.begin(), selected.units.end()); // the table order decides, not the load order
                        const auto setup = skirmish::ai_setup(skirmish::SkirmishStart{}, inputs.value(), selected);
                        for (const auto& [id, value] : *setup.content.catalog_tech_levels) if (id == shared) return value;
                        return std::nullopt;
                    };
                    expect(battle_level({}) == 4, "GA-20: without a unit of the shared id the first candidate answers");
                    expect(battle_level({"Synth_Oivrhnpff4k4"}) == 0, "GA-20: the selected unit answers for the shared id");
                    expect(battle_level({"SYNTH_QLU1MOI5PTT3", "SYNTH_OIVRHNPFF4K4"}) == 4, "GA-20: the higher level wins when its unit is first");
                    expect(battle_level({"SYNTH_OIVRHNPFF4K4", "SYNTH_QLU1MOI5PTT3"}) == 0, "GA-20: the lower level wins when its unit is first");
                }
                const auto cyclic = eawr::data::with_overrides(loaded.value().catalog, std::array{
                    eawr::data::ValueOverride{"Bolt_Authored", "Variant_Of_Existing_Type", {"Bolt_Inherits"}}});
                expect(static_cast<bool>(cyclic), "GA-20: the variant cycle overlay is admitted");
                if (cyclic) {
                    const auto looped = skirmish::read_start_inputs(fixture, filesystem.value(), cyclic.value(), tables);
                    expect(looped && !level(looped.value(), "Bolt_Inherits") && level(looped.value(), "Bolt_Untagged") == 0,
                        "GA-20: a variant cycle has no level, and the other types keep theirs");
                }
            }
        }
        std::filesystem::remove_all(directory);
    }
    // A playable faction no station names keeps its dropdown entry; Start refuses it with the named project limit,
    // and an affiliation matches case-insensitively with any number of candidates.
    {
        skirmish::SetupMap many;
        many.path = "data/art/maps/_mp_space_many.ted";
        many.name = "Many";
        many.metadata.capacity = 2;
        many.metadata.new_markers = true;
        many.metadata.start_positions = std::vector<eawr::assets::Vec2f>(2);
        many.teams = {{0, {"Rebel", "Empire", "Underworld", "CIS", "Republic"}}, {1, {"Rebel", "Empire", "Underworld", "CIS", "Republic"}}};
        const std::array many_maps{many};
        skirmish::SetupSelection pick;
        pick.map = many.path;
        pick.slots[0].faction = "cis";
        pick.slots[1].faction = "REPUBLIC";
        pick.slots[1].team = 1;
        expect(static_cast<bool>(skirmish::setup_options(pick, many_maps)),
            "fourth and fifth station candidates start, matched case-insensitively");
        pick.slots[1].faction = "Alpha_Fleet";
        const auto refused = skirmish::setup_options(pick, many_maps);
        expect(!refused && refused.error().message.starts_with("Project limit:")
            && refused.error().message.find("Alpha_Fleet") != std::string::npos,
            "a playable faction without a station is refused at Start, by name, as a project limit");
    }
    eawr::assets::Map authored;
    authored.kind = eawr::assets::MapKind::space;
    authored.lobby.capacity = 9;
    authored.lobby.levels = 5;
    authored.lobby.custom = false;
    authored.lobby.new_markers = false;
    authored.lobby.game_types = "";
    expect(skirmish::setup_map_eligible(authored), "WSS-03: ordinary list does not restrict new markers or game types");
    skirmish::SetupMapQuery query;
    query.custom = true;
    expect(!skirmish::setup_map_eligible(authored, query), "official map excluded from custom list");
    authored.lobby.custom = true;
    expect(skirmish::setup_map_eligible(authored, query) && !skirmish::setup_map_eligible(authored),
        "WSS-07: header custom flag determines list independently of source layer and filename");
    query.minimum_capacity = 10;
    expect(!skirmish::setup_map_eligible(authored, query), "minimum capacity is an authored header filter");
    query.minimum_capacity = 2; query.minimum_levels = 6;
    expect(!skirmish::setup_map_eligible(authored, query), "minimum levels is an authored header filter");
    query.minimum_levels = 0; query.owner = 2;
    expect(!skirmish::setup_map_eligible(authored, query), "missing required owner rejects restricted query");
    authored.lobby.owner = 2;
    expect(skirmish::setup_map_eligible(authored, query), "matching authored owner admits restricted query");
    query.owner.reset(); query.terrain = 4;
    expect(!skirmish::setup_map_eligible(authored, query), "missing required terrain rejects restricted query");
    authored.lobby.terrain = 4;
    expect(skirmish::setup_map_eligible(authored, query), "matching authored terrain admits restricted query");
    query.terrain.reset(); query.new_markers_only = true;
    expect(!skirmish::setup_map_eligible(authored, query), "new-marker restriction applies only when requested");
    query.new_markers_only = false; query.game_type = "MODE";
    expect(!skirmish::setup_map_eligible(authored, query), "nonempty game-type filter excludes empty authored text");
    authored.lobby.game_types = "OTHER MODE";
    expect(skirmish::setup_map_eligible(authored, query), "game-type filter matches authored substring");
    query.game_type.clear(); authored.kind = eawr::assets::MapKind::land;
    expect(!skirmish::setup_map_eligible(authored, query), "space query excludes land header regardless of name");
    query.kind = skirmish::setup_map_kind(tactical::BattleDomain::land);
    expect(skirmish::setup_map_eligible(authored, query), "land query admits the authored land header");
    authored.kind = eawr::assets::MapKind::space;
    expect(!skirmish::setup_map_eligible(authored, query), "land query excludes the authored space header");
    query.kind = skirmish::setup_map_kind(tactical::BattleDomain::space);
    expect(skirmish::setup_map_eligible(authored, query), "space domain query preserves ordinary map eligibility");
    authored.kind = eawr::assets::MapKind::space; authored.lobby.capacity.reset();
    expect(!skirmish::setup_map_eligible(authored, query), "unknown or malformed capacity never becomes a lobby default");
    skirmish::SetupMap map;
    map.path = "data/art/maps/_mp_space_example.ted";
    map.name = "Example";
    map.metadata.capacity = 9;
    map.metadata.new_markers = true;
    map.metadata.start_positions = std::vector<eawr::assets::Vec2f>(3);
    map.teams = {{0, {"Rebel", "Empire"}}, {1, {"Rebel", "Empire"}}, {2, {"Rebel"}}};
    const std::array maps{map};
    skirmish::SetupSelection selection;
    selection.map = map.path;
    auto options = skirmish::setup_options(selection, maps);
    expect(options && options.value().map == map.path && options.value().slots->size() == 2
        && options.value().slots->at(0).human && !options.value().slots->at(1).human
        && options.value().slots->at(0).fleet.empty(), "setup passes map and both slots without M2 demonstration fleets");
    selection.slots[0].faction = "Empire";
    selection.slots[1].faction = "Rebel";
    selection.slots[0].team = 1;
    selection.slots[1].team = 2;
    options = skirmish::setup_options(selection, maps);
    expect(options && options.value().slots->at(0).team == 1 && options.value().slots->at(0).faction == "Empire"
        && options.value().slots->at(1).team == 2, "non-default faction and authored team survive mapping");
    // WSS-31: the copied record's space win condition reaches the start options; text that names neither
    // evidenced condition leaves the data's default (no victory override).
    expect(!options.value().victory_condition, "no copied record leaves the data's victory default");
    auto victory = selection;
    victory.match = skirmish::MatchOptions{};
    victory.match->tactical_win_condition = "SKIRMISH_ALL_ENEMY_UNITS_DESTROYED";
    auto chosen = skirmish::setup_options(victory, maps);
    expect(chosen && chosen.value().victory_condition
        && *chosen.value().victory_condition == eawr::sim::tactical::VictoryCondition::all_enemy_units_destroyed,
        "WSS-31: all enemy units destroyed is passed to the start");
    victory.match->tactical_win_condition = "SKIRMISH_SPACE_ENEMY_STARBASE_DESTROYED";
    chosen = skirmish::setup_options(victory, maps);
    expect(chosen && chosen.value().victory_condition
        && *chosen.value().victory_condition == eawr::sim::tactical::VictoryCondition::enemy_starbase_destroyed,
        "WSS-31: the starbase condition is passed to the start");
    victory.match->tactical_win_condition = "SKIRMISH_ALL_ENEMY_BASE_COMPONENTS_DESTROYED";
    chosen = skirmish::setup_options(victory, maps);
    expect(chosen && !chosen.value().victory_condition,
        "WSS-31: a land condition in the record leaves the data's default");
    auto bad = selection;
    for (const auto level : {3U, 255U}) {
        bad = selection; bad.slots[1].difficulty = static_cast<tactical::AiLevel>(level);
        for (const bool local : {true, false}) {
            const auto invalid = skirmish::validate_setup_slots(bad.slots, map.metadata, local);
            expect(!invalid && invalid.error().message == "Choose a valid AI difficulty level.",
                "canonical local/network validation refuses out-of-range AI levels");
        }
    }
    bad = selection;
    bad.map = "data/art/maps/_mp_land_example.ted";
    expect(!skirmish::setup_options(bad, maps), "unlisted/land maps rejected");
    bad = selection; bad.slots[1].team = 1;
    expect(!skirmish::setup_options(bad, maps), "allied-only lobby rejected");
    bad = selection; bad.slots[1].team = 3;
    expect(!skirmish::setup_options(bad, maps), "unavailable team rejected");
    bad = selection; bad.slots[1].faction = "Empire";
    expect(!skirmish::setup_options(bad, maps), "faction without station on selected team rejected");
    bad = selection; bad.slots[0].faction = "Underworld";
    expect(!skirmish::setup_options(bad, maps), "unavailable Underworld station rejected");
    bad = selection; bad.slots[1].human = true;
    expect(!skirmish::setup_options(bad, maps), "second human rejected");
    bad = selection; bad.slots[0].human = false;
    expect(!skirmish::setup_options(bad, maps), "missing local human rejected");
    bad = selection; bad.slots[1].slot = 1;
    expect(!skirmish::setup_options(bad, maps), "duplicate slot rejected");
    bad = selection; bad.slots[0].fleet = {"Example_Ship"};
    expect(!skirmish::setup_options(bad, maps), "hidden fleet override rejected");
    auto unavailable = maps;
    unavailable[0].unavailable = "Map data is malformed.";
    expect(!skirmish::setup_options(selection, unavailable), "unavailable map rejected");
    auto roster = selection;
    roster.slots.push_back({4, "Rebel", 2, false, {}});
    expect(static_cast<bool>(skirmish::setup_options(roster, maps)), "WSS-17/18: same-faction teammates with sparse row indices start");
    roster.slots.back().faction = "Empire";
    expect(!skirmish::setup_options(roster, maps), "WSS-18: mixed-faction teammates block Start");
    roster.slots.back().team = 0;
    expect(static_cast<bool>(skirmish::setup_options(roster, maps)), "three homogeneous occupied starts are permitted");
    roster.slots.back().human = true;
    expect(!skirmish::setup_options(roster, maps), "WSS-14: nonhost local humans are rejected");
    roster.slots.back().human = false;
    roster.slots.back().team = 0xFFFFFFFFU;
    expect(!skirmish::setup_options(roster, maps), "WSS-17: unassigned teams cannot admit a new-marker Start");
    roster.slots.resize(1);
    expect(!skirmish::setup_options(roster, maps), "WSS-16: host with all other rows Open cannot Start");
    roster = selection;
    for (std::uint32_t row = 3; row <= 8; ++row) roster.slots.push_back({row, "Rebel", 2, false, {}});
    expect(static_cast<bool>(skirmish::setup_options(roster, maps)), "WSS-08: capacity nine permits eight local occupied rows");
    auto network_roster = roster;
    network_roster.slots.push_back({9, "Rebel", 2, false, {}});
    expect(static_cast<bool>(skirmish::setup_options(network_roster, maps)), "R-SETUP-01: local controls accept the ninth AI row");
    for (auto& row : network_roster.slots) row.human = true;
    expect(static_cast<bool>(skirmish::setup_options(network_roster, maps, false)),
        "network controls accept nine separate human rows on a nine-row map");
    auto eight_rows = maps; eight_rows[0].metadata.capacity = 8;
    expect(!skirmish::setup_options(network_roster, eight_rows, false),
        "eight-row maps refuse a ninth network human");
    auto repaired = network_roster;
    skirmish::repair_setup_selection(repaired, maps[0], false);
    expect(repaired.slots.size() == 9 && skirmish::setup_row_count(maps[0], false) == 9,
        "network map repair preserves the ninth authored row");
    skirmish::repair_setup_selection(repaired, eight_rows[0], false);
    expect(repaired.slots.size() == 8, "network map repair obeys an eight-row map");
    repaired = network_roster;
    skirmish::repair_setup_selection(repaired, maps[0]);
    expect(repaired.slots.size() == 9 && skirmish::setup_row_count(maps[0]) == 9,
        "R-SETUP-01: local map repair retains the ninth authored row");
    auto limited = maps;
    limited[0].teams[2].spawn_capacity = 2;
    const auto overflow = skirmish::setup_options(roster, limited);
    expect(static_cast<bool>(overflow), "WSS-54: setup allows team spawn overflow within total map capacity");
    limited[0].teams[2].spawn_capacity = 0;
    expect(static_cast<bool>(skirmish::setup_options(roster, limited)),
        "WSS-54: zero spawn markers do not add a lobby team limit");
    auto custom = map;
    custom.metadata.capacity = 4;
    custom.metadata.start_positions->resize(4);
    custom.teams = {{0, {"Rebel"}, 1}, {1, {"Empire"}, 1}, {2, {"Rebel"}, 1}, {3, {"Empire"}, 1}};
    skirmish::SetupSelection free_for_all;
    free_for_all.map = custom.path;
    free_for_all.slots = {{1, "Rebel", 0, true, {}}, {2, "Empire", 1, false, {}},
        {3, "Rebel", 2, false, {}}, {4, "Empire", 3, false, {}}};
    const std::array custom_maps{custom};
    expect(static_cast<bool>(skirmish::setup_options(free_for_all, custom_maps)), "four authored custom starts admit four-player FFA");
    free_for_all.slots.push_back({5, "Rebel", 0, false, {}});
    expect(!skirmish::setup_options(free_for_all, custom_maps), "custom map rejects a roster beyond authored capacity");
    roster.slots.push_back({9, "Rebel", 2, false, {}});
    expect(static_cast<bool>(skirmish::setup_options(roster, maps)), "R-SETUP-01: all nine local rows reach the start options");
    for (const auto capacity : {2U, 4U, 8U, 9U}) {
        auto authored_map = map; authored_map.metadata.capacity = capacity;
        expect(skirmish::setup_row_count(authored_map) == capacity, "local row count follows authored capacity");
    }
    auto smaller = map; smaller.metadata.capacity = 2;
    smaller.metadata.start_positions->resize(2);
    roster = {{}, {{1, "Rebel", 0, true, {}}, {8, "Empire", 7, false, {}}, {9, "Rebel", 2, false, {}}}};
    skirmish::repair_setup_selection(roster, smaller);
    expect(roster.map == smaller.path && roster.slots.size() == 2 && roster.slots[0].slot == 1
        && roster.slots[1].slot == 2 && roster.slots[1].team == 1,
        "WSS-08/09: map change drops excess rows, relocates survivor and clamps excessive team to last authored start");
    auto legacy = maps; legacy[0].metadata.new_markers = false;
    legacy[0].legacy_factions = {"Rebel", "Empire"};
    expect(static_cast<bool>(skirmish::setup_options(selection, legacy)), "WSS-19: legacy validation uses authored factions without new-marker start positions");
    auto legacy_selection = selection;
    for (auto& slot : legacy_selection.slots) { slot.faction = "Rebel"; slot.team = 0; }
    const auto legacy_denied = skirmish::setup_options(legacy_selection, legacy);
    expect(!legacy_denied && legacy_denied.error().logical_path == legacy[0].path,
        "WSS-19: missing second authored faction refuses with a map-located diagnostic");
    auto colours = selection;
    expect(static_cast<bool>(skirmish::select_setup_colour(colours, 1, 4)), "WSS-20: host can select a faction-independent palette entry");
    expect(static_cast<bool>(skirmish::select_setup_colour(colours, 2, 4)) && colours.slots[1].colour_index == 0U
        && colours.slots[0].colour_index == 4U, "WSS-21: edited duplicate moves to first unused entry, preserving another row's choice");
    colours.slots[1].colour_index = 4;
    expect(!skirmish::setup_options(colours, maps), "unrepaired local colour collision cannot Start");
    expect(!skirmish::select_setup_colour(colours, 2, 9), "palette indices outside nine authored entries reject deterministically");
    expect(!skirmish::select_setup_colour(colours, 8, 0), "Open rows have no colour record to edit");
    colours.slots[0].colour_index = 0;
    expect(!skirmish::select_setup_colour(colours, 2, 0, 1), "exhausted palette produces an input error");
    const auto tables = synthetic_tables();
    auto fixture = synthetic_fixture();
    const auto inputs = synthetic_inputs(tables);
    const auto original = skirmish::build_start(fixture, inputs);
    fixture.slots[0].colour_index = 2;
    fixture.slots[1].colour_index = 0;
    const auto changed = skirmish::build_start(fixture, inputs);
    expect(original && changed && original.value().setup == changed.value().setup
        && changed.value().players[0].colour->rgb == std::array<std::uint8_t, 3>{7, 8, 9}
        && changed.value().players[1].colour->constant == "MP_Color_Blue",
        "WSS-47/48: selected palette reaches players while tactical replay/hash state stays byte-identical");
    fixture.slots[0].colour_index = 3;
    expect(!skirmish::build_start(fixture, inputs), "runtime rejects a selected colour absent from the loaded palette");
    skirmish::MatchOptions defaults;
    defaults.credits = whole(7000); defaults.game_timer = 23; defaults.pre_built_base = true;
    auto edit = skirmish::begin_setup_options(selection, defaults);
    edit.value.allow_heroes = false; edit.value.free_starting_units = false; edit.custom = true;
    expect(!selection.match, "WSS-24: editing a copy and discarding it leaves staging unchanged");
    skirmish::accept_setup_options(selection, edit);
    options = skirmish::setup_options(selection, maps);
    expect(options && options.value().match && !options.value().match->allow_heroes
        && !options.value().match->free_starting_units && options.value().match->game_timer == 23
        && selection.custom_options, "WSS-22/24: Accept carries supported policy and retains hidden fields");
    edit = skirmish::begin_setup_options(selection, defaults);
    skirmish::reset_setup_options(edit, defaults);
    expect(edit.value == defaults && !edit.custom && !selection.match->allow_heroes,
        "WSS-22/24: Defaults resets only the copy until Accept");
    skirmish::accept_setup_options(selection, edit);
    expect(selection.match == defaults && !selection.custom_options, "accepted Defaults clears custom state");
    // DC-7 #8374: the lobby's cheats switch is off by default, a draft until Accept, and Defaults turns it back off.
    expect(!selection.cheats_permitted, "DC-7: a new setup has cheats off");
    edit = skirmish::begin_setup_options(selection, defaults);
    edit.cheats_permitted = true;
    expect(!selection.cheats_permitted, "DC-7: the cheats draft leaves the selection unchanged until Accept");
    skirmish::accept_setup_options(selection, edit);
    expect(selection.cheats_permitted, "DC-7: Accept carries the cheats switch");
    edit = skirmish::begin_setup_options(selection, defaults);
    expect(edit.cheats_permitted, "DC-7: reopening the options shows the accepted switch");
    skirmish::reset_setup_options(edit, defaults);
    expect(!edit.cheats_permitted && selection.cheats_permitted, "DC-7: Defaults turns the draft off, the selection only on Accept");
    skirmish::accept_setup_options(selection, edit);
    expect(!selection.cheats_permitted, "DC-7: accepted Defaults turns cheats off");
    auto no_forces_fixture = synthetic_fixture();
    no_forces_fixture.match = defaults;
    no_forces_fixture.match->free_starting_units = false;
    const auto no_forces = skirmish::build_start(no_forces_fixture, inputs);
    expect(no_forces && std::none_of(no_forces.value().units.begin(), no_forces.value().units.end(),
        [](const auto& unit) { return unit.role == skirmish::UnitRole::free_unit; }),
        "WSS-28: selected free-force off omits human and AI faction default rosters");
    expect(no_forces && std::count_if(no_forces.value().units.begin(), no_forces.value().units.end(),
        [](const auto& unit) { return unit.role == skirmish::UnitRole::station; }) == 3
        && std::count_if(no_forces.value().units.begin(), no_forces.value().units.end(),
        [](const auto& unit) { return unit.role == skirmish::UnitRole::fleet; }) == 2,
        "WSS-27/28: free-force off preserves explicit fleets and the existing station policy");

    auto no_station_inputs = inputs;
    std::erase_if(no_station_inputs.placements, [](const auto& placement) {
        return placement.type.ends_with("Space_Station");
    });
    no_forces_fixture.match->pre_built_base = false;
    no_forces_fixture.victory_condition = tactical::VictoryCondition::all_enemy_units_destroyed;
    const auto no_stations = skirmish::build_start(no_forces_fixture, no_station_inputs);
    expect(no_stations && no_stations.value().victory_condition == tactical::VictoryCondition::all_enemy_units_destroyed
        && std::none_of(no_stations.value().units.begin(), no_stations.value().units.end(),
            [](const auto& unit) { return unit.role == skirmish::UnitRole::station; }),
        "WSS-27/WBF-08: copied base-off policy needs no station markers and retains explicit typed victory");
    no_forces_fixture.pre_built_base = false;
    no_forces_fixture.match->pre_built_base = true;
    const auto base_on = skirmish::build_start(no_forces_fixture, no_station_inputs);
    expect(base_on && std::none_of(base_on.value().units.begin(), base_on.value().units.end(),
            [](const auto& unit) { return unit.role == skirmish::UnitRole::station; })
        && std::any_of(base_on.value().load_notes.begin(), base_on.value().load_notes.end(),
            [](const auto& note) { return note.code == "EAWR-LOAD-0460"; }),
        "WSS-27/SK-20: copied base-on policy without station markers starts, and says which team has none");

    auto policy_tables = synthetic_tables();
    for (const auto* tag : {"MP_Default_Credits", "Tactical_Build_Time_Multiplier", "Space_Elevated_Vulnerability_Factor",
        "Space_Elevated_Vulnerability_Duration", "Space_Reinforcement_Collision_Check_Distance"})
        policy_tables.constants.scalars.push_back({tag, whole(std::string_view(tag) == "MP_Default_Credits" ? 1000
            : std::string_view(tag) == "Space_Elevated_Vulnerability_Factor" ? -1 : 1), {}});
    auto special = unit_type("Policy_Upgrade", UnitKind::ship, "Rebel, Empire", 0);
    special.production.upgrade_object = true;
    special.special_unlocks = {{true, false, false}};
    special.consume_after_special_fire = true;
    policy_tables.units.push_back(special);
    for (auto& type : policy_tables.units) {
        type.hull = whole(100);
        type.production.build_cost_multiplayer = whole(100);
        type.production.build_time_seconds = whole(1);
        if (type.kind == UnitKind::station) {
            type.production.buildable = {{"Rebel", {"Cruiser", "Policy_Upgrade", "Fighter_Squadron"}},
                {"Empire", {"Cruiser", "Policy_Upgrade", "Fighter_Squadron"}}};
        }
    }
    auto policy_inputs = synthetic_inputs(policy_tables);
    for (auto& faction : policy_inputs.factions) faction.space_unit_cap = 25;
    policy_inputs.named_heroes = {skirmish::type_id("Cruiser")};
    policy_inputs.superweapons = {skirmish::type_id("Policy_Upgrade")};
    auto policy_fixture = synthetic_fixture(); policy_fixture.slots.resize(2);
    for (const bool allowed : {true, false}) {
        policy_fixture.match = defaults;
        policy_fixture.match->allow_heroes = allowed;
        policy_fixture.match->allow_superweapons = allowed;
        auto policy_start = skirmish::build_start(policy_fixture, policy_inputs);
        expect(static_cast<bool>(policy_start), "policy fixture starts");
        if (!policy_start) continue;
        auto rules = skirmish::economy_rules(policy_start.value(), policy_inputs, policy_tables);
        expect(static_cast<bool>(rules), "shared policy catalog binds");
        if (!rules) { std::cerr << rules.error().message << '\n'; continue; }
        if (allowed) for (const int limit : {5, 12, 0, -1}) {
            auto queue_tables = policy_tables;
            if (limit != 5) queue_tables.constants.scalars.push_back({"Max_Build_Queue", whole(limit), std::to_string(limit)});
            const auto queue_rules = skirmish::economy_rules(policy_start.value(), policy_inputs, queue_tables);
            const auto expected = static_cast<std::uint32_t>(std::max(0, limit));
            expect(queue_rules && queue_rules.value().max_queue == expected,
                "PU-14: an omitted limit defaults to five; authored signed limits bind human queue admission");
            if (!queue_rules) continue;
            std::vector<std::string> reference;
            for (const auto workers : {1U, 2U, 4U, 8U}) {
                auto queued = tactical::TacticalSession::create(policy_start.value().setup, {}, {}, {}, std::nullopt,
                    {}, {}, {}, queue_rules.value());
                expect(queued.has_value(), "PU-14: queue override session creates, including zero/negative limits");
                if (!queued) continue;
                for (const auto& player : queue_rules.value().players) {
                    const auto station = std::find_if(policy_start.value().units.begin(), policy_start.value().units.end(),
                        [&](const auto& unit) { return unit.role == skirmish::UnitRole::station && unit.state.owner == player.player; });
                    expect(station != policy_start.value().units.end(), "PU-14: each buyer has a producer");
                    if (station == policy_start.value().units.end()) continue;
                    for (std::uint64_t index = 0; index < 14; ++index)
                        expect(queued.value().submit({{0, player.player, index}, {station->state.entity_id},
                            tactical::BuyPayload{skirmish::type_id("Fighter_Squadron")}}).has_value(), "PU-14: buy submits");
                }
                const eawr::platform::ThreadWorkerAdapter executor(workers);
                const auto stepped = queued.value().step(executor);
                expect(stepped.has_value(), "PU-14: queue override tick completes");
                if (!stepped) continue;
                for (const auto& player : queue_rules.value().players) {
                    std::uint32_t accepted = 0;
                    std::uint32_t full = 0;
                    for (const auto& event : queued.value().snapshot()->events()) if (event.player == player.player) {
                        if (event.kind == tactical::EventKind::order_accepted && event.order == tactical::OrderKind::buy) ++accepted;
                        if (event.kind == tactical::EventKind::order_rejected && event.reason == tactical::RejectReason::queue_full) ++full;
                    }
                    expect(accepted == (player.ai ? 14U : expected) && full == (player.ai ? 0U : 14U - expected),
                        "PU-14: authored limit controls human purchases, AI queues remain unlimited");
                }
                const std::vector<std::string> hashes{stepped.value().state_sha256};
                if (reference.empty()) reference = hashes;
                expect(hashes == reference, "PU-14: queue admission stays equal on 1/2/4/8 workers");
            }
        }
        // PU-06 (legacy #11881): the losing-team bonus binds only with three teams that hold an account.
        if (allowed) {
            auto trio = policy_fixture;
            trio.slots = synthetic_fixture().slots;
            auto bonus_tables = policy_tables;
            bonus_tables.constants.losing_team_bonus = Fixed::from_raw(Fixed::scale / 4);
            auto teams = skirmish::build_start(trio, policy_inputs);
            expect(static_cast<bool>(teams), "PU-06: three players start");
            if (teams) {
                const auto two = skirmish::economy_rules(teams.value(), policy_inputs, bonus_tables);
                expect(two && two.value().players.size() == 3 && two.value().losing_team_bonus == Fixed{},
                    "PU-06: two lobby teams bind no bonus, whatever other sides the map has");
                for (auto& player : teams.value().players)
                    if (player.player.player_id == 3) player.player.team_id = 40;
                for (auto& player : teams.value().setup.players)
                    if (player.player_id == 3) player.team_id = 40;
                const auto three = skirmish::economy_rules(teams.value(), policy_inputs, bonus_tables);
                expect(three && three.value().losing_team_bonus == bonus_tables.constants.losing_team_bonus,
                    "PU-06: three lobby teams bind the authored bonus");
                bonus_tables.constants.losing_team_bonus = whole(-1);
                const auto negative = skirmish::economy_rules(teams.value(), policy_inputs, bonus_tables);
                expect(negative && negative.value().losing_team_bonus == Fixed{}, "PU-06: a negative value pays nothing");
            }
        }
        // WR-04: the authored allowance binds; stock and an absent row leave every fraction rounding up.
        if (allowed) for (const auto& [authored, expected] : {std::pair{std::optional<Fixed>{}, Fixed{}},
                 std::pair{std::optional(Fixed::from_raw(Fixed::scale / 4)), Fixed::from_raw(Fixed::scale / 4)},
                 std::pair{std::optional(whole(-1)), Fixed{}}, std::pair{std::optional(whole(3)), whole(1)}}) {
            auto allowance_tables = policy_tables;
            if (authored) allowance_tables.constants.scalars.push_back(
                {"Allow_Reinforcement_Percentage_Normalized", *authored, "authored"});
            const auto bound = skirmish::economy_rules(policy_start.value(), policy_inputs, allowance_tables);
            expect(bound && bound.value().population_allow_fraction == expected,
                "WR-04: Allow_Reinforcement_Percentage_Normalized binds the space population allowance");
        }
        expect(std::any_of(rules.value().players.begin(), rules.value().players.end(), [](const auto& player) { return player.ai; })
            && std::any_of(rules.value().players.begin(), rules.value().players.end(), [](const auto& player) { return !player.ai; }),
            "WSW-07: the production contract covers an AI and a human player");
        expect(std::all_of(rules.value().players.begin(), rules.value().players.end(), [&](const auto& player) {
            return player.credits == defaults.credits
                && player.start_tech == static_cast<std::uint32_t>(defaults.start_tech)
                && player.max_tech == static_cast<std::uint32_t>(defaults.max_tech);
        }), "WSS-52/WPR-02: selected cash and tech bind every player independently of default constants");
        if (allowed) {
            // Legacy #6809: an upgrade whose authored effect the project cannot apply yet is switched off with a
            // stated reason, so its card shows the disabled state instead of looking buyable and refusing. An
            // automatic income stream is applied (#6863): that upgrade is buyable.
            auto gate_tables = policy_tables;
            const auto income_upgrade = [&](const std::string_view name, const std::string_view style, const std::string_view previous = {}) {
                auto type = unit_type(std::string(name), UnitKind::ship, "Rebel, Empire", 0);
                type.production.upgrade_object = true;
                type.production.income = {{"Gate_Stream", whole(500), whole(60), true, true}};
                type.production.income.front().activation_style = std::string(style);
                type.production.removes_previous = std::string(previous);
                type.inactive_abilities = {"Income_Stream_Ability Gate_Stream"}; // the loader lists every authored node
                type.hull = whole(100);
                type.production.build_cost_multiplayer = whole(100);
                type.production.build_time_seconds = whole(1);
                return type;
            };
            gate_tables.units.push_back(income_upgrade("Income_Gate_Upgrade", "Event_Triggered"));
            gate_tables.units.push_back(income_upgrade("Income_Open_Upgrade", ""));
            gate_tables.units.push_back(income_upgrade("Income_Open_Upgrade_2", "", "Income_Open_Upgrade"));
            // The loader keeps one stream per source type: an upgrade authoring two streams stays gated.
            auto two_streams = income_upgrade("Income_Two_Streams_Upgrade", "");
            two_streams.production.income.push_back(two_streams.production.income.front());
            two_streams.production.income.back().name = "Gate_Stream_B";
            two_streams.inactive_abilities.push_back("Income_Stream_Ability Gate_Stream_B");
            gate_tables.units.push_back(std::move(two_streams));
            // WPR-22 step 4: a mod's faction choice is an effect-free upgrade that only replaces a hidden token,
            // which its station script creates; the card is buyable.
            auto join = unit_type("Join_Gate_Upgrade", UnitKind::ship, "Rebel, Empire", 0);
            join.production.upgrade_object = true;
            join.production.removes_previous = "Gate_Token";
            join.production.prerequisites = {"Gate_Token"};
            join.hull = whole(100);
            join.production.build_cost_multiplayer = whole(100);
            join.production.build_time_seconds = whole(1);
            gate_tables.units.push_back(std::move(join));
            // WBP-25: a modifier whose source value is a list of two names is buyable and raises no stream.
            auto listed = unit_type("Income_List_Upgrade", UnitKind::ship, "Rebel, Empire", 0);
            listed.production.upgrade_object = true;
            eawr::units::IncomeBonus list_bonus;
            list_bonus.name = "List_Bonus";
            list_bonus.multiplier = Fixed::from_raw(Fixed::scale + Fixed::scale / 5);
            list_bonus.target_source = "Income_Open_Upgrade,Income_Open_Upgrade_2";
            listed.production.income_bonuses.push_back(list_bonus);
            listed.inactive_abilities = {"Income_Stream_Mod_Ability List_Bonus"};
            listed.hull = whole(100);
            listed.production.build_cost_multiplayer = whole(100);
            listed.production.build_time_seconds = whole(1);
            load_extractor_research(gate_tables);
            auto extractor = listed;
            extractor.production.income_bonuses.front().target_source.clear();
            extractor.id = "Empty_Extractor_Upgrade";
            extractor.production.build_cost_campaign = whole(100);
            extractor.production.income_bonuses.front().activation_style = "Combat_Automatic";
            gate_tables.units.push_back(extractor);
            extractor.id = "Scripted_Extractor_Upgrade";
            extractor.lua_script = "Another_Effect";
            gate_tables.units.push_back(extractor);
            extractor.lua_script.clear();
            extractor.id = "Triggered_Extractor_Upgrade";
            extractor.production.income_bonuses.front().activation_style = "Event_Triggered";
            gate_tables.units.push_back(std::move(extractor));
            gate_tables.units.push_back(std::move(listed));
            for (auto& type : gate_tables.units) {
                if (type.kind != UnitKind::station) continue;
                for (auto& group : type.production.buildable) {
                    group.types.push_back("Income_Gate_Upgrade");
                    group.types.push_back("Income_Open_Upgrade");
                    group.types.push_back("Income_Open_Upgrade_2");
                    group.types.push_back("Income_Two_Streams_Upgrade");
                    group.types.push_back("Join_Gate_Upgrade");
                    group.types.push_back("Income_List_Upgrade");
                    group.types.push_back("Extractor_Upgrade1");
                    group.types.push_back("Extractor_Upgrade2");
                    group.types.push_back("Scripted_Extractor_Upgrade");
                    group.types.push_back("Triggered_Extractor_Upgrade");
                    group.types.push_back("Mixed_Extractor_Upgrade");
                    group.types.push_back("Empty_Extractor_Upgrade");
                }
                type.production.buildable_campaign = type.production.buildable;
            }
            const auto mixed = skirmish::type_id("Mixed_Extractor_Upgrade");
            const auto campaign_rules = skirmish::economy_rules(policy_start.value(), policy_inputs, gate_tables, true);
            expect(static_cast<bool>(campaign_rules), "WBP-25: campaign menus bind");
            const auto gate_rules = skirmish::economy_rules(policy_start.value(), policy_inputs, gate_tables);
            expect(static_cast<bool>(gate_rules), "WPR-22/33: the income-upgrade gate fixture binds");
            if (gate_rules) {
                bool checked = false;
                for (const auto& unit : policy_start.value().units) {
                    if (unit.role != skirmish::UnitRole::station) continue;
                    const auto* menu = gate_rules.value().menu(unit.state.type_id,
                        policy_start.value().setup.players[unit.state.owner - 1].faction_id);
                    const auto check_mixed = [&](const auto& rules) {
                        const auto* offers = rules.menu(unit.state.type_id,
                            policy_start.value().setup.players[unit.state.owner - 1].faction_id);
                        const auto* offer = offers ? offers->find(mixed) : nullptr;
                        const auto* empty = offers ? offers->find(skirmish::type_id("Empty_Extractor_Upgrade")) : nullptr;
                        expect(empty && empty->available == !rules.campaign,
                            "WBP-25: only skirmish admits standalone empty-source research");
                        const auto* upgrade = rules.upgrade(mixed);
                        expect(offer && offer->available && upgrade && upgrade->income_modifiers.size() == 1
                                && upgrade->income_modifiers.front().target_source == skirmish::type_id("Extractor"),
                            "WBP-25: the matching modifier keeps mixed research available in both modes");
                    };
                    check_mixed(gate_rules.value());
                    if (campaign_rules) check_mixed(campaign_rules.value());
                    const auto* gated = menu ? menu->find(skirmish::type_id("Income_Gate_Upgrade")) : nullptr;
                    const auto* income = menu ? menu->find(skirmish::type_id("Income_Open_Upgrade")) : nullptr;
                    const auto* income_two = menu ? menu->find(skirmish::type_id("Income_Open_Upgrade_2")) : nullptr;
                    const auto* two = menu ? menu->find(skirmish::type_id("Income_Two_Streams_Upgrade")) : nullptr;
                    const auto* open = menu ? menu->find(skirmish::type_id("Policy_Upgrade")) : nullptr;
                    const auto* choice = menu ? menu->find(skirmish::type_id("Join_Gate_Upgrade")) : nullptr;
                    const auto* list = menu ? menu->find(skirmish::type_id("Income_List_Upgrade")) : nullptr;
                    const auto* list_profile = gate_rules.value().upgrade(skirmish::type_id("Income_List_Upgrade"));
                    expect(list && list->available && list->disabled_reason.empty()
                            && list_profile && list_profile->income_modifiers.empty(),
                        "WBP-25: a modifier naming a list of two sources is buyable and matches no stream");
                    const auto extractor_id = skirmish::type_id("Extractor_Upgrade1");
                    const auto* research = menu ? menu->find(extractor_id) : nullptr;
                    const auto* profile = gate_rules.value().upgrade(extractor_id);
                    expect(research && research->available && research->disabled_reason.empty()
                            && profile && profile->income_modifiers.empty(),
                        "Extractor research without a stream source is buyable and applies no income modifier");
                    const auto* scripted = menu ? menu->find(skirmish::type_id("Scripted_Extractor_Upgrade")) : nullptr;
                    expect(scripted && !scripted->available, "WBP-25: an unsupported script keeps the research disabled");
                    const auto* triggered = menu ? menu->find(skirmish::type_id("Triggered_Extractor_Upgrade")) : nullptr;
                    expect(triggered && !triggered->available && !triggered->disabled_reason.empty(),
                        "A missing stream source does not bypass the activation style check");
                    expect(choice && choice->available && choice->disabled_reason.empty(),
                        "WPR-22: an upgrade whose only effect is replacing its previous upgrade is buyable");
                    expect(two && !two->available && !two->disabled_reason.empty(),
                        "WPR-15/16: an upgrade authoring two income streams stays gated with a reason (one stream per source type)");
                    expect(income_two && income_two->available && income_two->disabled_reason.empty(),
                        "WPR-22: the next income level, which removes the lower one, is buyable too");
                    expect(gated && !gated->available && !gated->disabled_reason.empty(),
                        "legacy #6809: an upgrade switched off by the unsupported-effect gate states why");
                    expect(income && income->available && income->disabled_reason.empty(),
                        "WPR-15/16: an upgrade whose only effect is an automatic income stream is buyable");
                    expect(open && open->available && open->disabled_reason.empty(),
                        "legacy #6809: an upgrade with a supported effect stays available without a reason");
                    checked = checked || gated != nullptr;
                }
                expect(checked, "legacy #6809: the gate fixture is listed in a station menu");
                // Compare against an idle extractor over the same periods, including payments during construction.
                const auto station = std::find_if(policy_start.value().units.begin(), policy_start.value().units.end(),
                    [](const auto& unit) { return unit.role == skirmish::UnitRole::station && unit.state.owner == 1; });
                expect(station != policy_start.value().units.end(), "WBP-25: player one has a producer");
                if (station == policy_start.value().units.end()) continue;
                auto start = skirmish::recording_setup(policy_fixture, policy_start.value());
                start.units.push_back({100000, skirmish::type_id("Extractor"), 1});
                const auto create = [&] {
                    return tactical::TacticalSession::create(start, {}, {}, {}, std::nullopt, {}, {}, {}, gate_rules.value());
                };
                auto live = create();
                auto idle = create();
                expect(live && idle, "WBP-25: extractor sessions bind");
                if (!live || !idle) continue;
                const auto producer = station->state.entity_id;
                const auto* seller = gate_rules.value().menu(station->state.type_id, start.players.front().faction_id);
                const auto next = skirmish::type_id("Extractor_Upgrade2");
                expect(!live.value().build_allowed(1, producer, next), "WBP-25: tier two requires tier one");
                const eawr::sim::InlineExecutor executor;
                // Build the pre-change purchase order independently of today's availability checks.
                const auto* previous = seller ? seller->find(mixed) : nullptr;
                expect(previous && previous->available, "WBP-25: old order has a seller");
                if (previous) {
                    tactical::TacticalReplay old_order{start, previous->build_frames + 2U,
                        {{{0, 1, 1}, {producer}, tactical::BuyPayload{mixed}}}, {}};
                    const auto bytes = tactical::write_replay(old_order);
                    const auto parsed = bytes ? tactical::parse_replay(bytes.value())
                        : eawr::core::Result<tactical::TacticalReplay>::failure(bytes.error());
                    expect(static_cast<bool>(parsed), "WBP-25: old mixed purchase parses");
                    if (parsed) {
                        auto playback = tactical::TacticalSession::from_replay(parsed.value(), {}, {}, {}, std::nullopt,
                            {}, {}, {}, gate_rules.value());
                        expect(static_cast<bool>(playback), "WBP-25: old mixed purchase loads");
                        if (playback) {
                            for (std::uint64_t frame = 0; frame < old_order.final_tick_count; ++frame)
                                expect(static_cast<bool>(playback.value().step(executor)), "WBP-25: purchase playback steps");
                            const auto& owned = playback.value().snapshot()->economy().front().completed;
                            expect(owned.size() == 1 && owned.front().type == mixed,
                                "WBP-25: the old mixed purchase still completes");
                        }
                    }
                }
                std::uint64_t tick = 0;
                std::int64_t spent = 0;
                for (const auto id : {skirmish::type_id("Extractor_Upgrade1"), next}) {
                    const auto* offer = seller ? seller->find(id) : nullptr;
                    expect(offer && offer->available && live.value().build_allowed(1, producer, id),
                        "WBP-25: the next extractor tier can be bought");
                    if (!offer) break;
                    expect(static_cast<bool>(live.value().submit({{tick, 1, tick + 1}, {producer}, tactical::BuyPayload{id}})),
                        "WBP-25: submit extractor purchase");
                    spent += offer->price.raw();
                    for (unsigned frame = 0; frame < offer->build_frames + 180; ++frame, ++tick) {
                        if (!live.value().step(executor) || !idle.value().step(executor)) {
                            expect(false, "WBP-25: extractor sessions step");
                            break;
                        }
                    }
                    const auto& paid = live.value().snapshot()->economy().front();
                    const auto& baseline = idle.value().snapshot()->economy().front();
                    expect(paid.player == 1 && paid.completed.size() == 1 && paid.completed.front().type == id,
                        "WBP-25: the purchased level replaces its predecessor");
                    expect(spent > 0 && baseline.credits.raw() - paid.credits.raw() == spent,
                        "WBP-25: both tiers charge their cost and leave stream payments unchanged");
                }
            }
        }
        auto missing_difficulty = policy_tables;
        missing_difficulty.ai_credit_multiplier.reset();
        auto defaulted_economy = skirmish::economy_rules(policy_start.value(), policy_inputs, missing_difficulty);
        expect(static_cast<bool>(defaulted_economy), "LSA-P5: missing selected AI credit data retains the default");
        if (defaulted_economy) expect(std::any_of(defaulted_economy.value().load_notes.pending.begin(),
            defaulted_economy.value().load_notes.pending.end(), [](const auto& note) {
                return note.code == "EAWR-LOAD-0353" && note.tag == "Credit_Multiplier"
                    && note.classification == eawr::core::LoadCategory::retail_accepts;
            }), "missing selected AI credit data retains its class B diagnostic");
        const auto recorded_setup = skirmish::recording_setup(policy_fixture, policy_start.value());
        expect(recorded_setup.skirmish && recorded_setup.skirmish->match.credits == defaults.credits,
            "WSS-52: recording retains selected credits independently of default constants");
        auto session = tactical::TacticalSession::create(recorded_setup, {}, {}, {}, std::nullopt, {}, {}, {}, rules.value());
        expect(static_cast<bool>(session), "policy admission session starts");
        if (!session) continue;
        std::uint32_t purchase_frames = 0;
        std::vector<tactical::PlayerId> purchase_players;
        for (const auto& unit : policy_start.value().units) {
            if (unit.role != skirmish::UnitRole::station) continue;
            const auto* menu = rules.value().menu(unit.state.type_id, policy_start.value().setup.players[unit.state.owner - 1].faction_id);
            expect(menu && (menu->find(skirmish::type_id("Cruiser")) != nullptr) == allowed
                && (menu->find(skirmish::type_id("Policy_Upgrade")) != nullptr) == allowed
                && menu->find(skirmish::type_id("Fighter_Squadron")), "WSS-29/30: policy filters listing while ordinary entries remain");
            expect(session.value().build_allowed(unit.state.owner, unit.state.entity_id, skirmish::type_id("Cruiser")) == allowed
                && session.value().build_allowed(unit.state.owner, unit.state.entity_id, skirmish::type_id("Policy_Upgrade")) == allowed,
                "WSS-29/30: authoritative eligibility applies to human and AI producers");
            if (allowed && menu) {
                const auto* option = menu->find(skirmish::type_id("Policy_Upgrade"));
                expect(option && option->available, "WSW-07: an unlock-only automatic upgrade is available in both station menus");
                if (option) purchase_frames = std::max({purchase_frames, option->build_frames, option->ai_build_frames});
                // The fixture has two stations for player one; buy one enabling object per player.
                if (std::find(purchase_players.begin(), purchase_players.end(), unit.state.owner) == purchase_players.end()) {
                    const auto submitted = session.value().submit({{0, unit.state.owner, 1}, {unit.state.entity_id},
                        tactical::BuyPayload{skirmish::type_id("Policy_Upgrade")}});
                    expect(static_cast<bool>(submitted), "WSW-07: player and AI purchases submit");
                    if (!submitted) std::cerr << submitted.error().message << '\n';
                    purchase_players.push_back(unit.state.owner);
                }
            }
        }
        std::vector<std::string> hashes;
        if (allowed) {
            expect(purchase_players.size() == rules.value().players.size(),
                "WSW-07: one producer submits the enabling purchase for each human and AI player");
            const eawr::sim::InlineExecutor executor;
            for (std::uint32_t frame = 0; frame < purchase_frames + 2; ++frame) {
                const auto tick = session.value().step(executor);
                expect(static_cast<bool>(tick), "WSW-07: player and AI unlock purchases complete");
                if (!tick) break;
                hashes.push_back(tick.value().state_sha256);
            }
            for (const auto& player : rules.value().players) {
                const auto views = session.value().snapshot()->economy();
                const auto view = std::find_if(views.begin(), views.end(), [&](const auto& account) { return account.player == player.player; });
                expect(view != views.end() && view->special_weapons_enabled && view->completed.size() == 1,
                    "WSW-07/08: player and AI economy views retain the enabling use object after purchase");
            }
        }
        const auto replay_fixture = skirmish::replay_fixture(policy_fixture, policy_inputs, recorded_setup);
        expect(replay_fixture && replay_fixture.value().slots.size() == policy_fixture.slots.size(),
            "recorded lobby players resolve the matching faction bindings");
        if (!replay_fixture) continue;
        const auto rebuilt = skirmish::build_start(replay_fixture.value(), policy_inputs);
        const auto rebound = rebuilt ? skirmish::economy_rules(rebuilt.value(), policy_inputs, policy_tables)
            : eawr::core::Result<tactical::EconomyRules>::failure(rebuilt.error());
        expect(rebound && rebound.value() == rules.value(), "recorded policy rebuilds the same purchase menus");
        if (!rebound) continue;
        for (int tick = 0; tick < 4; ++tick) {
            const auto step = session.value().step(eawr::sim::InlineExecutor{});
            expect(static_cast<bool>(step), "copied-policy source tick runs");
            if (step) hashes.push_back(step.value().state_sha256);
        }
        const auto bytes = tactical::write_replay(session.value().record());
        const auto parsed = bytes ? tactical::parse_replay(bytes.value())
            : eawr::core::Result<tactical::TacticalReplay>::failure(bytes.error());
        expect(static_cast<bool>(parsed), "policy session records and parses");
        if (!parsed) continue;
        auto replayed = tactical::TacticalSession::from_replay(parsed.value(), {}, {}, {}, std::nullopt,
            {}, {}, {}, rebound.value());
        expect(static_cast<bool>(replayed), "non-default policy replay accepts matching purchase content");
        if (replayed) {
            std::vector<std::string> reproduced;
            for (std::size_t tick = 0; tick < hashes.size(); ++tick) {
                const auto step = replayed.value().step(eawr::sim::InlineExecutor{});
                if (step) reproduced.push_back(step.value().state_sha256);
            }
            const auto recorded = tactical::write_replay(replayed.value().record());
            expect(reproduced == hashes && recorded && recorded.value() == bytes.value(),
                "policy replay reproduces every tick hash and replay byte");
        }
        auto wrong_rules = rebound.value();
        wrong_rules.match_policy.allow_heroes = !wrong_rules.match_policy.allow_heroes;
        const auto wrong = tactical::TacticalSession::from_replay(parsed.value(), {}, {}, {}, std::nullopt,
            {}, {}, {}, wrong_rules);
        expect(!wrong && wrong.error().message.find("match policy") != std::string::npos,
            "a replay with a different bound policy fails clearly before ticking");
    }
    // The header-prefix read (#5197) lists exactly what the whole-file read lists: a normal map, a root header over the 64 KiB
    // prefix (the prefix cannot decide, so the whole file does), a rejected map whose header fits the prefix while the file
    // does not, and a truncated root.
    {
        using Bytes = std::vector<std::byte>;
        const auto variant = [&](const std::string& name, const std::function<Bytes(const Bytes&, std::uint32_t)>& rewrite,
                                 const std::uint32_t capacity, const std::size_t expected_maps) {
            const auto directory = std::filesystem::temp_directory_path()
                / ("eawr-setup-prefix-" + name + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            setup_map_golden::write_team_corpus(directory, capacity);
            const auto ted = directory / "art/maps/team_contract.ted";
            Bytes original;
            {
                std::ifstream in(ted, std::ios::binary);
                const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                original.resize(raw.size());
                std::transform(raw.begin(), raw.end(), original.begin(), [](const char c) { return static_cast<std::byte>(c); });
            }
            std::uint32_t root_size{};
            for (unsigned i = 0; i < 4; ++i) root_size |= static_cast<std::uint32_t>(std::to_integer<unsigned>(original[4 + i])) << (8 * i);
            const Bytes rewritten = rewrite(original, root_size);
            { std::ofstream out(ted, std::ios::binary | std::ios::trunc); out.write(reinterpret_cast<const char*>(rewritten.data()), static_cast<std::streamsize>(rewritten.size())); }
            const eawr::vfs::MountSpec mount{.layer_id = "synthetic-prefix", .data_root = directory, .loose_logical_prefix = "data", .active_archives = {}};
            auto filesystem = eawr::vfs::Vfs::mount(std::span(&mount, 1));
            expect(static_cast<bool>(filesystem), "prefix variant " + name + " mounts");
            if (!filesystem) return;
            const eawr::data::Catalog empty;
            skirmish::SetupMapQuery prefix_query;
            skirmish::SetupMapQuery whole_query;
            whole_query.read_whole_headers = true;
            const auto by_prefix = skirmish::setup_maps(filesystem.value(), empty, prefix_query);
            const auto by_whole = skirmish::setup_maps(filesystem.value(), empty, whole_query);
            expect(by_prefix && by_whole && by_prefix.value().size() == expected_maps && by_whole.value().size() == expected_maps
                    && setup_map_golden::map_digest(by_prefix.value()) == setup_map_golden::map_digest(by_whole.value()),
                "prefix variant " + name + ": the header-prefix list is byte-identical to the whole-read list (" + std::to_string(expected_maps) + " map(s))");
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        };
        const auto put_u32 = [](Bytes& bytes, const std::size_t at, const std::uint32_t value) {
            for (unsigned i = 0; i < 4; ++i) bytes[at + i] = static_cast<std::byte>(value >> (8 * i));
        };
        const auto filler = [](const std::size_t count) { return Bytes(count, std::byte{0}); };
        // (a) a normal map, well under the prefix size.
        variant("normal", [](const Bytes& original, std::uint32_t) { return original; }, 4, 1);
        // (b) a root over 64 KiB: mini-chunks of an unknown id pad the root, so the header does not fit the prefix.
        variant("large-root", [&](const Bytes& original, const std::uint32_t root_size) {
            Bytes padded(original.begin(), original.begin() + 8 + root_size);
            for (unsigned count = 0; count < 340; ++count) {
                padded.push_back(std::byte{200});
                padded.push_back(std::byte{200});
                const Bytes payload = filler(200);
                padded.insert(padded.end(), payload.begin(), payload.end());
            }
            put_u32(padded, 4, static_cast<std::uint32_t>(padded.size() - 8));
            padded.insert(padded.end(), original.begin() + 8 + root_size, original.end());
            return padded;
        }, 4, 1);
        // (c) a rejected map (capacity 1 < 2) whose header fits the prefix while the file is over 64 KiB: the prefix decides.
        variant("rejected-large-file", [&](const Bytes& original, std::uint32_t) {
            Bytes padded = original;
            const std::size_t at = padded.size();
            padded.resize(at + 8 + 70000, std::byte{0});
            put_u32(padded, at, 9999);
            put_u32(padded, at + 4, 70000);
            return padded;
        }, 1, 0);
        // (d) a truncated root: the declared root size runs past the end of the file.
        variant("truncated-root", [](const Bytes& original, const std::uint32_t root_size) {
            return Bytes(original.begin(), original.begin() + 8 + root_size / 2);
        }, 4, 0);
        // (e) the same truncation on a file over 64 KiB: the prefix is cut inside the root and falls back to the whole file.
        variant("truncated-large", [&](const Bytes& original, const std::uint32_t root_size) {
            Bytes truncated(original.begin(), original.begin() + 8 + root_size / 2);
            put_u32(truncated, 4, root_size + 80000);
            truncated.resize(truncated.size() + 90000, std::byte{0});
            return truncated;
        }, 4, 0);
    }
}



} // namespace skirmish_start_test_support
