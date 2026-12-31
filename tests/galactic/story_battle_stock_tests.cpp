#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../support/temp_dir.hpp"
#include "../presentation/galactic/stock_hero_place.hpp"
#include "galactic_support.hpp"
#include "galactic/map_input.hpp"
#include "eawr/battle/start.hpp"
#include "../../src/campaign/galactic_ai_runtime.hpp"
#include "../../src/campaign/galactic_ai_usability.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/standalone_replay.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/data/retail_values.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/durability.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables_galactic.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// WST-45/50/51/55 on the installed FoC story campaign: a LINK_TACTICAL to a space mission queues a story battle, the battle
// runs the mission's plot and Lua script, and its end hands the plot's flags back and closes the battle-end screen for the
// galactic plots. The test overlays the campaign's main plot with a few events of its own and starts Tyber Zann at Yavin
// (both read from the installed data at run time and rewritten in a temporary folder), so no movement has to be driven.
// The walk then plays the unchanged campaign as a player would, from its start through the corruption tutorial to its first
// space mission (Mandalore's piracy mission) and on to the Yavin mission.
namespace {
namespace st = eawr::sim::galactic::story;
namespace cp = eawr::campaign;
namespace gc = eawr::sim::galactic;
namespace tt = eawr::sim::tactical;
namespace view = eawr::viewer::galactic;
using eawr::testing::galactic::find_hero_place;
using eawr::testing::must;
using galactic_test::expect;

constexpr std::string_view campaign_name = "Full_Story_Campaign_Underworld";
constexpr std::string_view plot_name = "Story_Campaign_Underworld.xml";
constexpr std::string_view mission_plot = "Story_Plots_Underworld_M02_SPACE.xml";

std::vector<eawr::vfs::MountSpec> base_mounts() {
    const auto root = eawr::testing::game_root();
    if (!root) throw std::runtime_error("the story battle test needs EAWR_EAW_GAME_ROOT");
    std::vector<eawr::vfs::MountSpec> mounts;
    for (const auto& [id, folder] : {std::pair{"expansion", "corruption"}, std::pair{"base", "GameData"}})
        mounts.push_back(must(eawr::vfs::resolve_manifest_mount(id, std::filesystem::path(*root) / folder / "Data")).mount);
    return mounts;
}

struct Installed {
    std::string campaign;
    std::shared_ptr<const eawr::vfs::Vfs> files;
    eawr::data::LoadResult loaded;
    eawr::data::galactic::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::CampaignSetupOptions options;
    explicit Installed(const std::vector<eawr::vfs::MountSpec>& mounts, std::string_view name = campaign_name)
        : campaign(name), files(std::make_shared<const eawr::vfs::Vfs>(must(eawr::vfs::Vfs::mount(mounts)))),
          loaded(must(eawr::data::load_catalog(*files, eawr::data::Profile::foc))),
          data(must(eawr::data::galactic::load_galactic_data(*files, loaded.catalog))),
          types(eawr::units::galactic_type_table(loaded.catalog)) {
        const auto* source = data.campaign(campaign);
        if (!source) throw std::runtime_error("installed campaign " + campaign + " missing");
        options.seed = 42;
        for (const auto& faction : data.factions) {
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

// A battle names an object type by the checksum of its name; this reads those back for the test's report.
std::map<tt::TypeId, std::string> tactical_type_names(const Installed& installed) {
    std::map<tt::TypeId, std::string> names;
    for (const auto& definition : installed.loaded.catalog.definitions())
        if (definition.category == eawr::data::Category::game_object) names.emplace(eawr::battle::type_id(definition.id), definition.id);
    return names;
}

std::string read_text(const eawr::vfs::Vfs& files, std::string_view path) {
    const auto bytes = must(files.open(path));
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

// WST-121: a battle's story line ends when its sound does, so a mission's dialogue chain runs at the pace of its speech
// (Underworld mission 9's intro: about 53 seconds of speech). The walk has no audio: it reads the length of the line's
// first speech file (English) from the file itself, MPEG audio frames or a WAVE header, and holds the line that long.
// A line with no readable file is held three seconds.
constexpr std::uint64_t unread_speech_ticks = 90;

std::optional<double> mpeg_audio_seconds(const std::span<const std::byte> bytes) {
    const auto at = [&](std::size_t i) { return std::to_integer<unsigned>(bytes[i]); };
    std::size_t i = 0;
    if (bytes.size() >= 10 && at(0) == 'I' && at(1) == 'D' && at(2) == '3')
        i = 10 + ((at(6) & 0x7FU) << 21 | (at(7) & 0x7FU) << 14 | (at(8) & 0x7FU) << 7 | (at(9) & 0x7FU));
    static constexpr unsigned layer3_kbps[2][15] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
        {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static constexpr unsigned rates[3] = {44100, 48000, 32000};
    double seconds = 0;
    bool any = false;
    while (i + 4 <= bytes.size()) {
        if (at(i) != 0xFF || (at(i + 1) & 0xE0U) != 0xE0U) { ++i; continue; }
        const unsigned version = at(i + 1) >> 3 & 3U, layer = at(i + 1) >> 1 & 3U;
        const unsigned bitrate = at(i + 2) >> 4, rate = at(i + 2) >> 2 & 3U, padding = at(i + 2) >> 1 & 1U;
        if (version == 1 || layer != 1 || bitrate == 0 || bitrate == 15 || rate == 3) { ++i; continue; }
        const bool mpeg1 = version == 3;
        const unsigned sample_rate = rates[rate] >> (mpeg1 ? 0 : version == 2 ? 1 : 2);
        const unsigned samples = mpeg1 ? 1152 : 576;
        const std::size_t length = (mpeg1 ? 144U : 72U) * layer3_kbps[mpeg1 ? 0 : 1][bitrate] * 1000U / sample_rate + padding;
        seconds += static_cast<double>(samples) / sample_rate;
        any = true;
        i += length;
    }
    if (!any) return std::nullopt;
    return seconds;
}

std::optional<double> wave_seconds(const std::span<const std::byte> bytes) {
    const auto word = [&](std::size_t i) {
        std::uint32_t value = 0;
        for (std::size_t k = 0; k < 4; ++k) value |= std::to_integer<std::uint32_t>(bytes[i + k]) << (8 * k);
        return value;
    };
    const auto tag = [&](std::size_t i, std::string_view name) {
        for (std::size_t k = 0; k < 4; ++k) if (std::to_integer<char>(bytes[i + k]) != name[k]) return false;
        return true;
    };
    if (bytes.size() < 12 || !tag(0, "RIFF") || !tag(8, "WAVE")) return std::nullopt;
    std::uint32_t byte_rate = 0;
    for (std::size_t i = 12; i + 8 <= bytes.size();) {
        const auto size = word(i + 4);
        if (tag(i, "fmt ") && i + 20 <= bytes.size()) byte_rate = word(i + 16);
        if (tag(i, "data")) return byte_rate == 0 ? std::nullopt : std::optional<double>(static_cast<double>(size) / byte_rate);
        i += 8 + size + (size & 1U);
    }
    return std::nullopt;
}

// The speech table's first file for each speech event, by the event's name as the table writes it.
std::map<std::string, std::string> speech_files(const eawr::vfs::Vfs& files) {
    std::map<std::string, std::string> table;
    const auto text = files.open("data/xml/speechevents.xml");
    if (!text) return table;
    const std::string xml(reinterpret_cast<const char*>(text.value().data()), text.value().size());
    for (std::size_t at = xml.find("<SpeechEvent Name=\""); at != std::string::npos; at = xml.find("<SpeechEvent Name=\"", at + 1)) {
        const auto name_from = at + std::string_view("<SpeechEvent Name=\"").size();
        const auto name_to = xml.find('"', name_from);
        const auto end = xml.find("</SpeechEvent>", name_from);
        const auto list = xml.find("<Files>", name_from);
        if (name_to == std::string::npos || list == std::string::npos || list > end) continue;
        std::istringstream words(xml.substr(list + 7, xml.find("</Files>", list) - list - 7));
        std::string first;
        if (words >> first) table.try_emplace(xml.substr(name_from, name_to - name_from), first);
    }
    return table;
}

void write_text(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
    if (!out) throw std::runtime_error("overlay write failed: " + path.string());
}

std::string event(std::string_view name, std::string_view type, std::vector<std::string> params, std::string_view reward = {},
    std::vector<std::string> reward_params = {}) {
    std::string out = "\t<Event Name=\"" + std::string(name) + "\">\n\t\t<Event_Type>" + std::string(type) + "</Event_Type>\n";
    for (std::size_t i = 0; i < params.size(); ++i)
        out += "\t\t<Event_Param" + std::to_string(i + 1) + ">" + params[i] + "</Event_Param" + std::to_string(i + 1) + ">\n";
    if (!reward.empty()) out += "\t\t<Reward_Type>" + std::string(reward) + "</Reward_Type>\n";
    for (std::size_t i = 0; i < reward_params.size(); ++i)
        out += "\t\t<Reward_Param" + std::to_string(i + 1) + ">" + reward_params[i] + "</Reward_Param" + std::to_string(i + 1) + ">\n";
    return out + "\t</Event>\n";
}

// The campaign's main plot, replaced: one second in, the Yavin mission's LINK_TACTICAL exactly as the stock plot authors it,
// then the events that read its end.
std::string campaign_plot() {
    return "<?xml version=\"1.0\" ?>\n<Story>\n"
        + event("Test_Start_Mission_Two", "STORY_ELAPSED", {"1"}, "LINK_TACTICAL", {"Yavin", "SPACE", "Underworld",
            "UM02_Remnants_Of_The_Death_Star.TED", "Rebel", "", std::string(mission_plot), "1", "0", "1", "0", "RETREAT_PLAYER", "0", "0"})
        + event("Test_Mission_Two_Won", "STORY_FLAG", {"Underworld_Mission_02_Win", "1", "GREATER_THAN_EQUAL_TO"})
        + event("Test_End_Screen", "STORY_GENERIC", {"battle_end_closed"})
        + event("Test_Mission_Two_Lost", "STORY_MISSION_LOST", {std::string(mission_plot)})
        + "</Story>\n";
}

struct Overlay {
    std::filesystem::path directory;
    ~Overlay() { eawr::testing::remove_temp_directory(directory); }
};

// `tiny`: replace the mission's own plot with a few events (hold ordinary victory, then win after three seconds, then set the
// win flag on STORY_VICTORY), so the battle ends by itself. Its small script answers one event with a Story_Event whose
// notification adds an objective that a second later is removed again (WST-139).
constexpr std::string_view tiny_script = R"LUA(
require("PGStoryMode")

function Definitions()
    StoryModeEvents = { Tiny_Ping = State_Tiny_Ping }
end

function State_Tiny_Ping(message)
    if message == OnEnter then
        Story_Event("TINY_PONG")
    end
end
)LUA";

std::vector<eawr::vfs::MountSpec> overlay(const Overlay& folder, bool tiny, const std::string& change_type = {}) {
    const auto base = base_mounts();
    const auto plain = std::make_shared<const eawr::vfs::Vfs>(must(eawr::vfs::Vfs::mount(base)));
    std::filesystem::create_directories(folder.directory / "xml");
    auto campaigns = read_text(*plain, "data/xml/campaigns_underworld_story.xml");
    const std::string ryloth = "Underworld, Ryloth, Tyber_Zann_Team_No_Peacebringer";
    const auto at = campaigns.find(ryloth);
    if (at == std::string::npos) throw std::runtime_error("Tyber's starting force is not where the test expects it");
    campaigns.replace(at, ryloth.size(), "Underworld, Yavin, Tyber_Zann_Team_No_Peacebringer");
    write_text(folder.directory / "xml" / "campaigns_underworld_story.xml", campaigns);
    write_text(folder.directory / "xml" / "story_campaign_underworld.xml", campaign_plot());
    if (tiny) {
        write_text(folder.directory / "xml" / "story_plots_underworld_m02_space.xml",
            "<?xml version=\"1.0\" ?>\n<Story_Mode_Plots>\n\t<Lua_Script>Tiny_Story_Probe</Lua_Script>\n"
            "\t<Active_Plot>Story_Underworld_M02_SPACE.xml</Active_Plot>\n</Story_Mode_Plots>\n");
        std::filesystem::create_directories(folder.directory / "scripts" / "story");
        write_text(folder.directory / "scripts" / "story" / "tiny_story_probe.lua", std::string(tiny_script));
        write_text(folder.directory / "xml" / "story_underworld_m02_space.xml", "<?xml version=\"1.0\" ?>\n<Story>\n"
            + event("Tiny_Begin", "STORY_ELAPSED", {"0"}, "ENABLE_VICTORY", {"0"})
            + event("Tiny_No_Fog", "STORY_ELAPSED", {"1"}, "ENABLE_FOW", {"0"})
            + event("Tiny_No_Reinforce", "STORY_ELAPSED", {"1"}, "DISABLE_REINFORCEMENTS", {"1"})
            + event("Tiny_Reinforce_Again", "STORY_ELAPSED", {"2"}, "DISABLE_REINFORCEMENTS", {"0", "Underworld"})
            + event("Tiny_Win", "STORY_ELAPSED", {"3"}, "VICTORY", {"Underworld"})
            + event("Tiny_Flag", "STORY_VICTORY", {"Underworld"}, "SET_FLAG", {"Underworld_Mission_02_Win", "1"})
            + event("Tiny_Ping", "STORY_ELAPSED", {"1"})
            + "\t<Event Name=\"Tiny_Pong\">\n\t\t<Event_Type>STORY_AI_NOTIFICATION</Event_Type>\n"
              "\t\t<Event_Param2>TINY_PONG</Event_Param2>\n\t</Event>\n"
            + "\t<Event Name=\"Tiny_Pong_Goal\">\n\t\t<Event_Type>STORY_TRIGGER</Event_Type>\n\t\t<Reward_Type>ADD_OBJECTIVE</Reward_Type>\n"
              "\t\t<Reward_Param1>TEXT_TINY_PONG</Reward_Param1>\n\t\t<Prereq>Tiny_Pong</Prereq>\n\t</Event>\n"
            + "\t<Event Name=\"Tiny_Pong_Goal_Off\">\n\t\t<Event_Type>STORY_ELAPSED</Event_Type>\n\t\t<Event_Param1>1</Event_Param1>\n"
              "\t\t<Reward_Type>REMOVE_OBJECTIVE</Reward_Type>\n\t\t<Reward_Param1>TEXT_TINY_PONG</Reward_Param1>\n"
              "\t\t<Prereq>Tiny_Pong_Goal</Prereq>\n\t</Event>\n"
            + (change_type.empty() ? std::string{} : event("Tiny_Change", "STORY_ELAPSED", {"1"}, "CHANGE_OWNER", {change_type, "Rebel"}))
            + "</Story>\n");
    }
    auto layered = base;
    layered.insert(layered.begin(), {"story-battle-overlay", folder.directory, "data", {}});
    return layered;
}

struct Run {
    std::optional<eawr::campaign::CampaignRoot> root;
    cp::GameSession* game{};
};

void story_battle(bool tiny) {
    const Overlay folder{std::filesystem::current_path() / ("story-battle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    const Installed installed(overlay(folder, tiny));
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    auto* game = root.game();
    const auto rebel = installed.player_of(plan, "Rebel");
    const auto underworld = installed.player_of(plan, "Underworld");
    eawr::platform::ThreadWorkerAdapter executor(1);
    // Tyber's company starts on Yavin's surface (the overlay); it goes up into orbit, as it would arrive in a fleet.
    gc::TypeId team{};
    for (const auto& binding : plan.type_bindings()) if (binding.original_type == "Tyber_Zann_Team_No_Peacebringer") team = binding.id;
    eawr::sim::EntityId tyber{};
    for (const auto& object : game->galaxy().snapshot()->actor_records())
        if (!object.dead && object.owner == underworld && object.original_type == team) tyber = object.id;
    if (!tyber) throw std::runtime_error("Tyber's company is not at Yavin");
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    must(game->submit({{game->completed_tick(), human, 1}, gc::LaunchFromSurface{{tyber}, 0, 0}}));
    std::vector<std::string> presented;
    bool battled{}, held{}, blocked{}, ended{}, starts_when_loaded{}, unfogged{}, both_grounded{}, one_allowed{};
    std::optional<cp::BattleResult> result;
    int after_end = 0;
    std::uint64_t sequence = 1, reported_line = 0, speech_reports = 0;
    // The stock mission: Escape during the intro, once its first speech line has been heard (WST-122).
    std::optional<std::uint64_t> escaped_at, objectives_at, pong_added_at, pong_removed_at;
    bool sandboxed{};
    for (int i = 0; i < 6000 && after_end < 30; ++i) {
        if (const auto* battle = game->battle(); !tiny && battle && game->conflict() && !escaped_at && speech_reports > 0
            && battle->completed_tick() >= 120) {
            escaped_at = battle->completed_tick();
            must(game->submit({{game->completed_tick(), human, ++sequence}, gc::StoryEscape{game->conflict()->id}}));
        }
        // WST-121: the battle's story speech, reported finished as a presentation without audio does.
        if (const auto* speech = game->battle_story_speech(); speech && !speech->lines.empty() && game->conflict()
            && speech->lines.front().line != reported_line) {
            reported_line = speech->lines.front().line;
            ++speech_reports;
            must(game->submit({{game->completed_tick(), human, ++sequence}, gc::StoryBattleSpeechDone{game->conflict()->id, reported_line}}));
        }
        const auto tick = must(game->step(executor));
        for (const auto& command : tick.battle_presentation)
            if (command.verb == cp::verb_story_presentation && !command.arguments.empty())
                if (const auto* type = std::get_if<std::string>(&command.arguments[0].data)) {
                    presented.push_back(*type);
                    if (*type == "ADD_OBJECTIVE" && !objectives_at && game->battle()) objectives_at = game->battle()->completed_tick();
                    const auto* goal = command.arguments.size() > 1 ? std::get_if<std::string>(&command.arguments[1].data) : nullptr;
                    if (goal && goal->starts_with("TEXT_TACTICAL_PRIMARY_")) sandboxed = true;
                    if (goal && *goal == "TEXT_TINY_PONG" && game->battle())
                        (*type == "ADD_OBJECTIVE" ? pong_added_at : pong_removed_at) = game->battle()->completed_tick();
                }
        if (const auto* battle = game->battle()) {
            battled = true;
            if (game->conflict()) starts_when_loaded = cp::linked_battle_starts_when_loaded(*game->conflict());
            held = held || battle->story_world().victory_waits > 0;
            unfogged = unfogged || battle->story_world().fog_off;
            const auto& grounded = battle->story_world().reinforcement_blocked;
            const bool rebel_grounded = std::binary_search(grounded.begin(), grounded.end(), rebel);
            const bool underworld_grounded = std::binary_search(grounded.begin(), grounded.end(), underworld);
            both_grounded = both_grounded || (rebel_grounded && underworld_grounded);
            one_allowed = one_allowed || (both_grounded && rebel_grounded && !underworld_grounded);
            const auto& blocks = battle->story_world().retreat_blocked;
            blocked = blocked || (std::binary_search(blocks.begin(), blocks.end(), rebel) && std::binary_search(blocks.begin(), blocks.end(), underworld));
            if (!tiny && battle->completed_tick() > 3600) break;
        }
        if (tick.result) { result = tick.result; ended = true; }
        if (ended) ++after_end;
    }
    const auto seen = [&](std::string_view type) { return std::find(presented.begin(), presented.end(), type) != presented.end(); };
    expect(battled, "WST-50: the LINK_TACTICAL queues the story battle and the battle is entered");
    expect(starts_when_loaded, "WST-128: the stock link shows no battle-pending dialog, so the battle starts once loaded");
    expect(held, "WGS-18: the mission plot holds ordinary victory (ENABLE_VICTORY 0)");
    expect(!sandboxed, "WGT-31: a battle the story launched loads no battle objectives plot");
    const auto& story = *game->story_engine();
    if (tiny) {
        expect(ended && result && result->winner == underworld, "WGS-130: the plot's VICTORY ends the battle for the Underworld");
        expect(unfogged, "WST-42: the plot's ENABLE_FOW 0 switches the battle's fog off");
        expect(pong_added_at && pong_removed_at, "WST-55: the script's Story_Event reaches the plot (its objective comes and goes)");
        // Retail M12: every objective a script notice completes is removed 150 frames later by its five-second event.
        expect(pong_added_at && pong_removed_at && *pong_removed_at == *pong_added_at + 30,
            "WST-139: the notice's objective is given in the tick of the call, a full second before its removal");
        if (pong_added_at && pong_removed_at)
            std::cerr << "tiny notice objective: added at " << *pong_added_at << ", removed at " << *pong_removed_at << '\n';
        expect(both_grounded && one_allowed,
            "WST-43: DISABLE_REINFORCEMENTS with no faction blocks both sides, and 0 with a faction allows that side again");
        expect(story.reinforcement_blocked(rebel) && !story.reinforcement_blocked(underworld)
                && story.state().fog_off == std::optional<bool>(true),
            "WST-42/43: the ended battle leaves its reinforcement block and the fog switch to the campaign");
        expect(story.flag("Underworld_Mission_02_Win") == std::optional<std::int64_t>(1)
                && story.triggered(plot_name, "TEST_MISSION_TWO_WON"),
            "WST-62: the mission's win flag reaches the galactic plots");
        expect(story.triggered(plot_name, "TEST_END_SCREEN") && !story.triggered(plot_name, "TEST_MISSION_TWO_LOST"),
            "WST-50/114: the linked battle closes its skipped battle-end screen; the mission is not lost");
    } else {
        expect(blocked, "DISABLE_RETREAT blocks both sides' retreat in the stock mission");
        expect(seen("HIDE_AUTORESOLVE") && seen("SET_ADVISOR"), "the mission's begin rewards reach the battle presentation");
        expect(seen("ADD_OBJECTIVE"), "WST-55: the mission script's Story_Event reaches the plot (its objectives appear)");
        expect(speech_reports > 0, "WST-121: the mission's speech lines wait in the battle's speech queue until they are reported");
        // The intro plays about 32 seconds without Escape; its cleanup adds the objectives.
        expect(escaped_at && objectives_at && *objectives_at < *escaped_at + 150,
            "WST-122: Escape during the intro reaches the script's Story_Handle_Esc, which skips the intro to its objectives");
    }
}

// WGT-31: an ordinary space battle of the story campaign (one the story did not launch) runs the battle objectives plot: its
// display is enabled at once, and two seconds in (battle frame 60, as in retail's captures of the campaign's ordinary battles)
// the player, who attacks, has the objective TEXT_TACTICAL_PRIMARY_SPACE_ATTACK. The overlay replaces the campaign's main plot
// by one that does nothing; the Underworld's fleet at Ryloth then attacks the Hutts at Shola.
std::vector<eawr::vfs::MountSpec> sandbox_overlay(const Overlay& folder) {
    const auto base = base_mounts();
    std::filesystem::create_directories(folder.directory / "xml");
    write_text(folder.directory / "xml" / "story_campaign_underworld.xml",
        "<?xml version=\"1.0\" ?>\n<Story>\n" + event("Test_Idle", "STORY_ELAPSED", {"100000"}) + "</Story>\n");
    auto layered = base;
    layered.insert(layered.begin(), {"sandbox-battle-overlay", folder.directory, "data", {}});
    return layered;
}

void sandbox_battle() {
    const Overlay folder{std::filesystem::current_path() / ("sandbox-battle-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    const Installed installed(sandbox_overlay(folder));
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    auto* game = root.game();
    const auto underworld = installed.player_of(plan, "Underworld");
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    gc::PlanetId ryloth{}, shola{};
    for (const auto& row : plan.locations()) if (row.planet) {
        if (row.original_type == "Ryloth") ryloth = row.planet->id;
        if (row.original_type == "Shola") shola = row.planet->id;
    }
    eawr::sim::EntityId fleet{};
    for (const auto& row : game->galaxy().snapshot()->fleets())
        if (row.owner == underworld && row.orbit == ryloth && !row.members.empty()) fleet = row.id;
    if (!ryloth || !shola || !fleet) throw std::runtime_error("the Underworld has no fleet at Ryloth or Shola is absent");
    std::uint64_t sequence = 0;
    must(game->submit({{game->completed_tick(), human, ++sequence}, gc::MoveFleet{fleet, {ryloth, shola}, {}}}));
    eawr::platform::ThreadWorkerAdapter executor(1);
    eawr::sim::EntityId answered{};
    bool battled{}, ordinary{}, attacks{};
    std::optional<std::uint64_t> display_at, first_tick;
    std::vector<std::pair<std::uint64_t, std::string>> added;
    for (int i = 0; i < 20000; ++i) {
        if (const auto pending = game->pending_conflict_view(human); pending && pending->choice_ready && pending->conflict.id != answered) {
            answered = pending->conflict.id;
            must(game->submit({{game->completed_tick(), human, ++sequence}, gc::BattleChoice{answered, true}}));
        }
        const auto tick = must(game->step(executor));
        const auto* battle = game->battle();
        for (const auto& command : tick.battle_presentation) {
            if (command.verb != cp::verb_story_presentation || command.arguments.empty() || !battle) continue;
            const auto* type = std::get_if<std::string>(&command.arguments[0].data);
            const auto* first = command.arguments.size() > 1 ? std::get_if<std::string>(&command.arguments[1].data) : nullptr;
            if (type && *type == "ENABLE_OBJECTIVE_DISPLAY" && !display_at) display_at = battle->completed_tick();
            if (type && *type == "ADD_OBJECTIVE" && first) added.emplace_back(battle->completed_tick(), *first);
        }
        if (battle) {
            battled = true;
            if (!first_tick) first_tick = battle->completed_tick();
            if (const auto* conflict = game->conflict()) {
                ordinary = conflict->story_plot.empty() && !conflict->corruption_mission;
                attacks = conflict->defender != underworld;
            }
            if (battle->completed_tick() >= 150) break;
        }
    }
    std::cerr << "first battle tick seen " << (first_tick ? std::to_string(*first_tick) : "none") << ", objective display at "
              << (display_at ? std::to_string(*display_at) : "none") << '\n';
    for (const auto& [at, text] : added) std::cerr << "sandbox objective at battle tick " << at << ": " << text << '\n';
    expect(battled && ordinary && attacks, "WGT-31: the Underworld's fleet from Ryloth starts an ordinary battle at the Hutts' Shola");
    // Retail enables it at battle frame 1, the battle plot's first service (WST-11).
    expect(display_at && *display_at <= 2, "WGT-31: the objectives plot enables the objectives display at its first service");
    expect(added.size() == 1 && added.front().second == "TEXT_TACTICAL_PRIMARY_SPACE_ATTACK" && added.front().first == 60,
        "WGT-31: at battle frame 60 the attacking player has the objective to attack, and no other objective");
}

// WST-40 CHANGE_OWNER in a story battle: the first run finds a type the Underworld fields, the second runs the tiny plot
// with a reward that gives one object of that type to the Rebel.
std::map<eawr::sim::EntityId, std::pair<tt::TypeId, tt::PlayerId>> battle_units(const std::string& change_type) {
    const Overlay folder{std::filesystem::current_path() / ("story-change-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    const Installed installed(overlay(folder, true, change_type));
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    auto* game = root.game();
    const auto underworld = installed.player_of(plan, "Underworld");
    gc::TypeId team{};
    for (const auto& binding : plan.type_bindings()) if (binding.original_type == "Tyber_Zann_Team_No_Peacebringer") team = binding.id;
    eawr::sim::EntityId tyber{};
    for (const auto& object : game->galaxy().snapshot()->actor_records())
        if (!object.dead && object.owner == underworld && object.original_type == team) tyber = object.id;
    if (!tyber) throw std::runtime_error("Tyber's company is not at Yavin");
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    must(game->submit({{game->completed_tick(), human, 1}, gc::LaunchFromSurface{{tyber}, 0, 0}}));
    eawr::platform::ThreadWorkerAdapter executor(1);
    std::map<eawr::sim::EntityId, std::pair<tt::TypeId, tt::PlayerId>> units;
    for (int i = 0; i < 6000; ++i) {
        must(game->step(executor));
        if (const auto* battle = game->battle(); battle && battle->completed_tick() >= 75) {
            for (const auto& unit : battle->units()) units[unit.entity_id] = {unit.type_id, unit.owner};
            break;
        }
    }
    return units;
}

void story_change_owner() {
    const Installed installed(base_mounts());
    const auto plan = installed.plan();
    const auto underworld = installed.player_of(plan, "Underworld");
    const auto rebel = installed.player_of(plan, "Rebel");
    const auto before = battle_units({});
    const auto names = tactical_type_names(installed);
    tt::TypeId type{};
    for (const auto& [id, row] : before) if (row.second == underworld && names.contains(row.first)) { type = row.first; break; }
    if (!type) throw std::runtime_error("the story battle fields no named Underworld type");
    const auto name = names.at(type);
    std::cout << "battle change owner: " << name << '\n';
    const auto after = battle_units(name);
    std::size_t changed{};
    for (const auto& [id, row] : after)
        if (row.first == type && row.second == rebel && before.contains(id) && before.at(id).second == underworld) ++changed;
    expect(changed >= 1, "WST-40: the battle plot's CHANGE_OWNER gives a unit of the named type to the Rebel");
}

// The space missions' plots but Carida's, replaced by ones that win after three seconds (and set the mission's win flag, as the stock
// plot does on its victory), so the walk can go on past them.
std::vector<eawr::vfs::MountSpec> missions_overlay(const Overlay& folder) {
    std::filesystem::create_directories(folder.directory / "xml");
    const auto lower = [](std::string text) {
        for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return text;
    };
    const auto tiny = [&](const std::string& plot, std::string_view flag) {
        write_text(folder.directory / "xml" / lower("Story_Plots_" + plot + ".xml"), "<?xml version=\"1.0\" ?>\n<Story_Mode_Plots>\n"
            "\t<Active_Plot>Story_" + plot + ".xml</Active_Plot>\n</Story_Mode_Plots>\n");
        std::string events = event("Tiny_Begin", "STORY_ELAPSED", {"0"}, "ENABLE_VICTORY", {"0"})
            + event("Tiny_Win", "STORY_ELAPSED", {"3"}, "VICTORY", {"Underworld"});
        if (!flag.empty()) events += event("Tiny_Flag", "STORY_VICTORY", {"Underworld"}, "SET_FLAG", {std::string(flag), "1"});
        write_text(folder.directory / "xml" / lower("Story_" + plot + ".xml"), "<?xml version=\"1.0\" ?>\n<Story>\n" + events + "</Story>\n");
    };
    tiny("Underworld_Mandalore_Piracy_Story", "");
    tiny("Underworld_M02_SPACE", "Underworld_Mission_02_Win");
    tiny("Underworld_M12_SPACE", "Underworld_Mission_12_Win");
    auto layered = base_mounts();
    layered.insert(layered.begin(), {"story-walk-overlay", folder.directory, "data", {}});
    return layered;
}

std::vector<view::InputPlanet> input_planets(const gc::GalacticSnapshot& snapshot) {
    std::vector<view::InputPlanet> result;
    for (const auto& planet : snapshot.planets()) result.push_back({planet.id, {}, planet.owner, true});
    return result;
}

// A script error the original raises too, so it is not one of ours (MIS-C4): an AI plan's `Weave` moves its taskforce to
// `Project_By_Unit_Range(enemy, tf)`, and the attacked-unit handler's kite moves the unit to
// `Project_By_Unit_Range(attacker, friendly)`; on identical positions that warns and returns nothing, and the taskforce's
// or the unit's `Move_To` with no destination is then a script error that stops the plan (FH-41). Only those errors, right
// after that warning in the same plan thread, are let through.
[[nodiscard]] bool original_raises_too(const std::string& previous, const std::string& error) {
    return previous.find("Project_By_Unit_Range -- unable to project: positions are identical") != std::string::npos
        && (error.find("TaskForce order: no destination") != std::string::npos
            || error.find("Move_To -- Parameter 1 is not a valid destination for unit") != std::string::npos);
}

void check_original_raises_too() {
    const std::string warning = "Project_By_Unit_Range -- unable to project: positions are identical.";
    const std::string error = "thread 0: EAWR-SCRIPT-0210: #5.Move_To: TaskForce order: no destination (at DATA/SCRIPTS/LIBRARY/PGTASKFORCE.LUA:222)";
    expect(original_raises_too(warning, error), "MIS-C4: the no-destination error right after the identical-positions warning is the original's");
    expect(!original_raises_too("", error), "MIS-C4: a lone no-destination error still counts");
    expect(!original_raises_too("thread 0: some other note", error), "MIS-C4: a no-destination error after another note still counts");
    expect(!original_raises_too(warning, "thread 0: EAWR-SCRIPT-0210: #5.Attack_Target: no target"), "MIS-C4: another error after the warning still counts");
    const std::string kite = "thread 0: Move_To -- Parameter 1 is not a valid destination for unit TEAM";
    expect(original_raises_too(warning, kite), "MIS-C4: the kite's unit Move_To error right after the warning is the original's");
    expect(!original_raises_too("", kite), "MIS-C4: a lone unit Move_To error still counts");
    expect(!original_raises_too(warning, "thread 0: Attack_Move -- Parameter 1 is not a valid destination for unit TEAM"),
        "MIS-C4: another order's destination error after the warning still counts");
}

// The local player's side of the session: every order goes in as the viewer sends it; galactic story speech ends as soon as
// it starts and a battle's story line when its speech file would have played out; a battle prompt is answered (Fight for a
// forced battle, otherwise Resolve) and a battle summary is acknowledged.

struct Walk {
    Walk(cp::GameSession& session, gc::SeatId local, gc::PlayerId owner, const eawr::platform::ThreadWorkerAdapter& workers)
        : game(session), seat(local), player(owner), executor(workers) {}
    cp::GameSession& game;
    gc::SeatId seat;
    gc::PlayerId player;
    const eawr::platform::ThreadWorkerAdapter& executor;
    gc::PlayerId empire{}; // whose fleets besiege the player's planets
    std::map<std::string, gc::PlanetId> planets;
    std::map<std::string, gc::TypeId> types;
    std::string plot{plot_name};                   // the campaign's main plot, whose events the walk waits on
    std::string saboteur{"Underworld_Saboteur"};   // the unit whose drop on a planet opens the corruption menu
    std::vector<std::string> market_items; // a black market item's id is its position here, from one
    std::uint64_t sequence{};
    eawr::sim::EntityId answered{}, acknowledged{};
    std::uint64_t begun{}; // the land mission whose Begin was pressed (WST-123)
    std::vector<std::string> refused, presented, battles;
    std::vector<eawr::sim::EntityId> unpaid; // the subjects of the player's orders refused for want of credits
    std::optional<cp::BattleResult> result;
    std::uint64_t battle_ticks{};
    std::function<void()> on_tick; // a check that watches every battle tick
    std::vector<std::string> problems; // error diagnostics and script errors, each once
    std::vector<std::string> battle_notes; // every distinct battle script report, for the battle log
    std::map<std::pair<std::uint64_t, std::int64_t>, std::string> last_script_note; // per script instance and thread

    // Space battles are played with the orders a player gives with the mouse, from what a player sees: the enemies in view,
    // the radar blips the mission's script puts up, and whether its cinematic holds the controls. Once a second, while the
    // controls are free: Tyber Zann's ship flies to the nearest blip (a mission's pick-ups count only for him) and attacks an
    // enemy that carries one; every other ship and squadron attacks the nearest enemy in view and otherwise follows him. With
    // no blip to go for, the fleet goes for the nearest enemy in view, then sweeps the map as a player looks for one.
    // `unit`: the blip was put on a ship or other unit (a blip on a map marker stands at the marker's place).
    struct Blip { eawr::sim::math::Vec3 position; eawr::sim::EntityId object{}; bool unit{}; };
    const std::map<tt::TypeId, std::string>* type_names{};
    eawr::sim::EntityId battle_conflict{};
    std::map<std::string, Blip> blips;
    bool controls_locked{};
    std::optional<std::uint64_t> controls_released; // the battle tick the script first hands the controls back
    std::vector<eawr::sim::math::Vec3> sweep;
    std::map<eawr::sim::EntityId, eawr::sim::math::Vec3> defences;
    std::map<eawr::sim::EntityId, std::string> foes; // the enemies the player has seen, until they die
    eawr::sim::EntityId focus_target{};
    eawr::sim::EntityId chaser{};                    // the enemy the escort keeps off a hurt leader, until it dies or leaves
    std::map<eawr::sim::EntityId, bool> resting;     // a leader out of the fight until his shield is back
    std::map<eawr::sim::EntityId, bool> escort_resting; // an escort ship out of the fight until its shield is back
    std::map<eawr::sim::EntityId, bool> sheltering;  // a hurt leader held back until no armed enemy is near him
    struct Progress { eawr::sim::EntityId target{}; double left{}; std::uint64_t since{}; };
    Progress progress; // the target's lowest health seen, and when it last fell
    std::map<std::string, std::uint64_t> blips_reached; // when the leader was last at a blip (defences-first walks)
    std::uint64_t battle_line{}, battle_line_until{}, battle_line_reported{}; // the battle speech line heard now (WST-121)
    const eawr::vfs::Vfs* files{};                     // where the walk reads a speech line's length
    std::map<std::string, std::string> speech_table;   // speech event -> its first file
    std::map<std::string, std::uint64_t> speech_ticks; // speech event -> ticks it is heard
    std::vector<eawr::sim::math::Vec3> dangers; // armed enemies Tyber had to keep clear of: the search avoids them
    bool sweep_again{}; // the escort-led search has run out once: it now goes near the defences and dangers too
    Progress sweep_progress; // the escort-led search's point: the nearest its toughest ship got, and when
    std::uint64_t sweep_looked{}; // when the escort-led search last went for a point (a fight in between starts the count again)
    std::set<eawr::sim::EntityId> visited;      // still, unarmed objects a player has flown up to and looked at
    std::uint64_t next_reinforcement{};
    std::size_t pool_before{};
    // The walkthrough's tactics, used where the walk plays a mission as the walkthrough does: each ship uses its weapon
    // ability when an enemy is near, StarVipers drop buzz droids, Skiprays go for a Star Destroyer's hangars, then its engines.
    bool walkthrough{};
    std::map<std::pair<eawr::sim::EntityId, std::size_t>, std::uint64_t> ability_tried;
    std::map<eawr::sim::EntityId, eawr::sim::math::Vec3> home; // where each of the player's ships was first seen
    // What a mission's objective text tells the player to do with a unit: the unit type, the type it is sent to, and the way
    // the walkthrough takes it there. The first leg runs to the map's edge, each later one until the unit lines up with the
    // destination; then it flies on to it. Kuat: "capture the Eclipse" with the boarding shuttle, routed north then west
    // along the map edge (docs/behaviour/walks/gc-story.md, MIS-C4).
    enum class Heading { north, south, east, west };
    struct Errand { std::string carrier, destination; std::vector<Heading> route; };
    std::vector<Errand> errands{{"UM12_BOARDING_SHUTTLE", "ECLIPSE_SUPER_STAR_DESTROYER", {Heading::north, Heading::west}}};
    std::map<eawr::sim::EntityId, std::size_t> legs; // each errand unit's leg of its route once it has set off
    bool hold_errand{}; // the errand unit waits until its way is clear (see the errand step)
    // Once the plot gives this objective, every ship without a ward of its own guards this ship (`m12pool`: the Eclipse
    // at the Super Star Destroyer stage).
    std::string rally_objective, rally_ship;
    // The player presses Escape once during the battle's intro, as the bench's pilot does (`m12pool`); the script's Escape
    // handler skips the intro to its end (WST-122).
    bool skip_intro{}, intro_skipped{};
    // The ships the story names as the one to beat, which a player's fleet concentrates on when it is in view. Carida: Thrawn's
    // flagship (damaging it brings Bossk over).
    // Bespin's piracy mission: the convoys' Tibanna gas shuttles (Imperial landing craft, or freighters when the Rebels defend).
    // Kuat, once the Eclipse is taken (MIS-C5): the starbases (their objective, which with the Rebels' defeat brings the Super
    // Star Destroyer), that Super Star Destroyer, and the Rebels' hero, the Millennium Falcon, whose death defeats the Rebels.
    std::vector<std::string> priorities{"ADMONITOR_STAR_DESTROYER_NO_ENGINE_HARDPOINT", "IMPERIAL_LANDING_CRAFT", "MERCHANT_FREIGHTER",
        "UM12_STAR_BASE", "UM12_SUPER_STAR_DESTROYER", "MILLENNIUM_FALCON"};
    // A ship the player has taken over and fires as the walkthrough does: its type and the ability it fires at the story's
    // named ship, else at the nearest big armed enemy (Kuat, MIS-C5: the captured Eclipse's superlaser). Re-given every 300
    // ticks; the ability answers only when it is ready.
    std::vector<std::pair<std::string, tt::AbilityKind>> prizes{{"ECLIPSE_SUPER_STAR_DESTROYER", tt::AbilityKind::super_laser}};
    // Ships that guard one of the player's ships once the player has it: they stay beside it and fight what comes near it
    // (Kuat, MIS-C5: the Crusaders and the Peacebringer beside the Eclipse; Carida: the Crusaders beside the Peacebringer,
    // which the Empire's fighters and bombers hunt).
    std::vector<std::pair<std::string, std::string>> guards{{"CRUSADER_GUNSHIP", "ECLIPSE_SUPER_STAR_DESTROYER"},
        {"THE_PEACEBRINGER", "ECLIPSE_SUPER_STAR_DESTROYER"}};
    // Abilities a ship aims at a point, used on the escort's target (Kessel: the IG-2000's Corrupt Systems, the StarVipers' Buzz
    // Droids), and the tick each ship may use its ability again.
    std::vector<std::pair<std::string, tt::AbilityKind>> area_abilities;
    std::string pad_build; // what a pad the player holds is given to build (Kessel: a plasma satellite)
    std::vector<std::pair<std::string, tt::AbilityKind>> fight_abilities; // switched on in a fight (Kessel: the Crusaders' Laser Defense)
    std::map<eawr::sim::EntityId, std::uint64_t> ability_ready;
    std::map<eawr::sim::EntityId, bool> recharging; // a lone leader backing off while his shield recharges
    std::set<eawr::sim::EntityId> at_start; // every object at the player's first look at the battle
    // Kessel's piracy mission: the objective is to destroy the satellite's defences, so they come before the ships beside them.
    bool defences_first{};
    // The leader's health share below which he leaves the escort's fight (Kessel: the IG-2000 is the mission, and he also leaves
    // it while his shield recharges).
    double leader_retreat{0.5};
    // Carida: the mission is lost with Tyber's ship, so he leaves the fight while his shield recharges and waits behind the
    // escort's toughest ship.
    bool shield_rest{};
    // Kessel: when the objective is the defences, an escort ship of frigate size or more leaves the fight for its start once its
    // shield is nearly down and comes back once it is mostly up, as a player saves a ship the defences and the Victory wear down.
    bool escort_shield_rest{};
    // What an objective tells the player to do at the place the mission marks on the radar: the unit type, which flies to the
    // marked place and switches the ability on there, then stays. It is there when the mission takes the blip away, or within
    // 140 m on the map. Bespin: "activate the Interdictor at the designated location".
    std::vector<std::pair<std::string, tt::AbilityKind>> marked_jobs{{"INTERDICTOR_CRUISER", tt::AbilityKind::interdict}};
    struct Job { std::string blip; eawr::sim::math::Vec3 spot; bool done{}; };
    std::map<eawr::sim::EntityId, Job> jobs; // each unit's marked place, kept when the mission takes the blip away
    std::uint64_t job_report{};
    // The ship the mission is lost with, which leads the fleet (name fragments, lower case): Tyber Zann's, or IG-88's IG-2000
    // in Kessel's piracy mission.
    std::vector<std::string> leaders{"tyber"};
    struct Seen { std::string type; double health{}; };
    std::map<eawr::sim::EntityId, Seen> fleet; // the player's ships at the last look, for the report of losses
    std::uint64_t next_look{};
    struct Standing { std::string order; std::uint64_t since{}; };
    std::map<eawr::sim::EntityId, Standing> standing; // each unit's last order, re-given only when it changes or goes stale
    std::size_t orders{};
    std::vector<std::string> battle_log;
    // The fleet first holds where it starts and fights the ships that come at it there, as the player's fleet left there does in
    // the original (Kessel, MIS-C8): it moves on once a minute has passed without an enemy ship within 3000 of its start, or
    // after two minutes when none has come. A unit fights an enemy only while it is within 1200 of the unit's own start (MIS-C12).
    bool hold_start{};
    std::uint64_t hold_limit{}; // the longest hold in ticks, however many ships keep coming; 0: no limit
    bool hold_over{};
    bool hold_contact{};
    std::uint64_t hold_quiet{};
    eawr::sim::EntityId hold_target{};

    // Runs after the corruption menu opens and before its choice is made (a tutorial's lesson may hold the choice back).
    std::function<bool()> before_choice;

    void submit(gc::CommandPayload payload) { must(game.submit({{game.completed_tick(), seat, ++sequence}, std::move(payload)})); }
    [[nodiscard]] std::string type_name(const tt::TypeId type) const {
        if (type_names) if (const auto found = type_names->find(type); found != type_names->end()) return found->second;
        return "type " + std::to_string(type);
    }
    static double metres(const eawr::sim::math::Fixed value) {
        return static_cast<double>(value.raw()) / static_cast<double>(eawr::sim::math::Fixed::scale);
    }
    static double distance(const eawr::sim::math::Vec3& a, const eawr::sim::math::Vec3& b) {
        const double x = metres(a.x) - metres(b.x), y = metres(a.y) - metres(b.y), z = metres(a.z) - metres(b.z);
        return std::sqrt(x * x + y * y + z * z);
    }
    void order(const cp::ConflictRecord& conflict, const tt::PlayerId me, std::vector<eawr::sim::EntityId> units, tt::CommandPayload payload) {
        tt::PlayerCommand command{{game.battle()->completed_tick(), me, 0}, std::move(units), std::move(payload)};
        if (conflict.tactical.controllers) { command.origin = tt::CommandOrigin::seat; command.issuing_seat = seat; }
        auto body = tt::encode_command_body(command, conflict.tactical);
        if (!body) { battle_log.push_back("order not encodable: " + body.error().message); return; }
        submit(gc::TacticalLayerCommand{conflict.id, tt::command_body_opcode(command), std::move(body).value()});
        ++orders;
    }
    // The script's presentation as the battle HUD reads it: radar blips and the control lock. A new battle starts clean.
    void watch(const cp::GameTick& tick) {
        if (const auto* conflict = game.conflict(); conflict && conflict->id != battle_conflict) {
            battle_conflict = conflict->id;
            blips.clear(); sweep.clear(); standing.clear(); defences.clear(); home.clear(); fleet.clear(); focus_target = {}; chaser = {}; resting.clear(); escort_resting.clear(); progress = {}; blips_reached.clear(); ability_ready.clear(); recharging.clear(); at_start.clear(); dangers.clear(); sweep_again = false; sweep_progress = {}; sweep_looked = 0; visited.clear(); next_reinforcement = 0; pool_before = 0; jobs.clear(); job_report = 0; legs.clear();

            battle_line = battle_line_until = battle_line_reported = 0;
            controls_locked = false;
            intro_skipped = false;
            controls_released.reset();
            next_look = 0;
        }
        const auto text = [](const auto& value) { return std::get_if<std::string>(&value.data); };
        for (const auto& command : tick.battle_presentation) {
            if (command.verb == eawr::script::foc::verb_lock_controls && !command.arguments.empty())
                if (const auto* flag = std::get_if<bool>(&command.arguments[0].data)) {
                    if (controls_locked && !*flag && !controls_released && game.battle()) controls_released = game.battle()->completed_tick();
                    controls_locked = *flag;
                }
            if (command.verb != eawr::script::foc::verb_presentation_call || command.arguments.size() < 2) continue;
            const auto* call = text(command.arguments[0]);
            const auto* name = text(command.arguments[1]);
            if (!call || !name) continue;
            if (*call == "Remove_Radar_Blip") blips.erase(*name);
            if (*call != "Add_Radar_Blip" || command.arguments.size() < 6) continue;
            const auto* x = text(command.arguments[2]); const auto* y = text(command.arguments[3]);
            const auto* z = text(command.arguments[4]); const auto* object = text(command.arguments[5]);
            if (!x || !y || !z || !object) continue;
            using eawr::sim::math::Fixed;
            const eawr::sim::EntityId on = *object == "-" ? eawr::sim::EntityId{} : eawr::sim::EntityId{std::stoull(*object)};
            blips[*name] = {{Fixed::from_raw(std::stoll(*x)), Fixed::from_raw(std::stoll(*y)), Fixed::from_raw(std::stoll(*z))}, on,
                on && game.battle() && game.battle()->unit_state(on)};
        }
    }
    void give(const cp::ConflictRecord& conflict, const tt::PlayerId me, const tt::UnitState& unit, const std::string& what,
        tt::CommandPayload payload) {
        auto& last = standing[unit.entity_id];
        const auto now = game.battle()->completed_tick();
        if (last.order == what && now < last.since + 450) return; // a player re-clicks a standing order now and then
        if (last.order != what) battle_log.push_back("tick " + std::to_string(now) + ": " + type_name(unit.type_id) + " " + what);
        last = {what, now};
        order(conflict, me, {unit.entity_id}, std::move(payload));
    }
    void fly() {
        const auto* battle = game.battle();
        const auto* conflict = game.conflict();
        if (skip_intro && battle && conflict && conflict->id == battle_conflict && controls_locked && !intro_skipped && !battle->outcome()
            && battle->completed_tick() >= 120) {
            intro_skipped = true;
            battle_log.push_back("tick " + std::to_string(battle->completed_tick()) + ": Escape during the intro");
            submit(gc::StoryEscape{conflict->id});
        }
        if (!battle || !conflict || conflict->id != battle_conflict || battle->domain() != tt::BattleDomain::space || battle->outcome()
            || controls_locked) return;
        const auto now = battle->completed_tick();
        if (now < next_look) return;
        next_look = now + 30;
        const auto view = game.battle_view(seat);
        if (!view || !view.value().commandable) return;
        const auto me = view.value().perspective;
        const auto players = battle->players();
        const auto mine = std::find_if(players.begin(), players.end(), [&](const auto& row) { return row.player_id == me; });
        if (mine == players.end()) return;
        const auto index = static_cast<std::size_t>(mine - players.begin());
        std::set<eawr::sim::EntityId> craft, seen;
        // A squadron is ordered as one: its container stands for it, where its first live craft is.
        std::map<eawr::sim::EntityId, tt::UnitState> flight_lead;
        for (const auto& squadron : battle->squadrons()) {
            craft.insert(squadron.members.begin(), squadron.members.end());
            for (const auto member : squadron.members)
                if (const auto state = battle->unit_state(member)) { flight_lead.emplace(squadron.container, *state); break; }
        }
        for (const auto& instance : view.value().instances)
            if ((instance.visible_to & (std::uint64_t{1} << index)) != 0) seen.insert(instance.entity_id);
        // The published snapshot carries the teams as the mission script left them (Make_Ally, TL-24): a player cannot
        // attack an ally, so the pilot never picks one.
        const auto live = battle->snapshot();
        const auto hostile = [&](const tt::PlayerId owner) {
            if (live) return owner != me && tt::players_hostile(live->players(), me, owner);
            const auto row = std::find_if(players.begin(), players.end(), [&](const auto& other) { return other.player_id == owner; });
            return owner != me && row != players.end() && row->team_id != mine->team_id;
        };
        const auto named = [&](const tt::TypeId type) {
            auto name = type_name(type);
            for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return std::any_of(leaders.begin(), leaders.end(), [&](const auto& part) { return name.find(part) != std::string::npos; });
        };
        // The leader's own ship (COR_TYBER_INTERCEPTOR, IG-2000), as against a ship that only carries him.
        const auto own_ship = [&](const tt::UnitState& unit) { return named(unit.type_id) || (unit.purchase_type != 0 && named(unit.purchase_type)); };
        const auto tyber = [&](const tt::UnitState& unit) {
            return own_ship(unit) || std::any_of(unit.contained.begin(), unit.contained.end(), [&](const auto& rider) { return named(rider.type_id); });
        };
        const auto armed = [&](const tt::UnitState& unit) {
            const auto lead_craft = flight_lead.find(unit.entity_id);
            const auto* profile = battle->combat().find(lead_craft == flight_lead.end() ? unit.type_id : lead_craft->second.type_id);
            return profile && !profile->weapons.empty();
        };
        // Enemies worth shooting: the ones in view that are armed or that move (a still, unarmed object such as a data pod is
        // something to pick up, not a target).
        const auto all_units = battle->units();
        std::vector<tt::UnitState> flights; // the squadrons, each where its first live craft is
        for (const auto& unit : all_units)
            if (const auto found = flight_lead.find(unit.entity_id); found != flight_lead.end()) {
                flights.push_back(unit);
                flights.back().position = found->second.position;
            }
        std::vector<tt::UnitState> listed(all_units.begin(), all_units.end());
        for (auto& unit : listed)
            for (const auto& flight : flights) if (flight.entity_id == unit.entity_id) unit = flight;
        const std::span<const tt::UnitState> units(listed);
        std::vector<const tt::UnitState*> ours, theirs, pickups;
        for (const auto& unit : units) {
            // A lone fighter (IG-88's IG-2000) is a squadron of one whose container is the craft itself.
            if (craft.contains(unit.entity_id) && !flight_lead.contains(unit.entity_id)) continue;
            const bool moves = battle->motion().find(unit.type_id) || flight_lead.contains(unit.entity_id);
            if (unit.owner == me && moves) ours.push_back(&unit);
            else if (hostile(unit.owner) && (seen.contains(unit.entity_id) || (flight_lead.contains(unit.entity_id)
                         && seen.contains(flight_lead.at(unit.entity_id).entity_id)))
                && (battle->durability_state(unit.entity_id) || flight_lead.contains(unit.entity_id))) {
                if (armed(unit) || moves) theirs.push_back(&unit);
                else if (!visited.contains(unit.entity_id)) pickups.push_back(&unit);
            }
        }
        if (ours.empty() || now < 60) return; // the player's first look at the battle
        const auto upper = [](std::string text) {
            for (auto& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return text;
        };
        // A ship's shape as its health bars show it: the lower of its hull and its destroyable hardpoints (a ship's hardpoints
        // take the hits aimed at them, and some ships die with the last one, HD-02).
        const auto health = [&](const tt::UnitState& unit) {
            const auto state = battle->durability_state(unit.entity_id);
            const auto* profile = battle->durability().find(unit.type_id);
            if (!state || !profile || profile->max_hull <= eawr::sim::math::Fixed{}) return 1.0;
            double share = metres(state->hull) / metres(profile->max_hull), left = 0.0, full = 0.0;
            for (std::size_t i = 0; i < profile->hardpoints.size() && i < state->hardpoints.size(); ++i)
                if (profile->hardpoints[i].destroyable) { left += metres(state->hardpoints[i]); full += metres(profile->hardpoints[i].max_health); }
            return full > 0.0 ? std::min(share, left / full) : share;
        };
        // The share of a ship's shield that is up (one without a shield: all of it).
        const auto shield_share = [&](const tt::UnitState& unit) {
            const auto state = battle->durability_state(unit.entity_id);
            const auto* profile = battle->durability().find(unit.type_id);
            if (!state || !profile || profile->max_shields <= eawr::sim::math::Fixed{}) return 1.0;
            return metres(state->shields) / metres(profile->max_shields);
        };
        const auto hurt = [&](const tt::UnitState& unit) {
            if (!defences_first && !shield_rest) return health(unit) < leader_retreat;
            auto& rest = resting[unit.entity_id];
            if (shield_share(unit) < 0.25) rest = true;
            else if (shield_share(unit) > 0.9) rest = false;
            return rest || health(unit) < leader_retreat;
        };
        // The point `far` from `centre` on the side of `side`.
        const auto beside = [](const eawr::sim::math::Vec3& centre, const eawr::sim::math::Vec3& side, const double far) {
            using eawr::sim::math::Fixed;
            const double dx = metres(side.x) - metres(centre.x), dy = metres(side.y) - metres(centre.y);
            const double length = std::max(1.0, std::sqrt(dx * dx + dy * dy));
            return eawr::sim::math::Vec3{Fixed::from_raw(static_cast<std::int64_t>((metres(centre.x) + dx / length * far) * Fixed::scale)),
                Fixed::from_raw(static_cast<std::int64_t>((metres(centre.y) + dy / length * far) * Fixed::scale)), side.z};
        };
        // Tyber Zann's ship leads (an armed one before a shuttle); every ship that carries him is kept alive.
        const tt::UnitState* lead{};
        for (const auto* unit : ours) if (tyber(*unit) && (!lead || (armed(*unit) && !armed(*lead)))) lead = unit;
        for (const auto* unit : ours) home.try_emplace(unit->entity_id, unit->position);
        if (at_start.empty()) for (const auto& unit : units) at_start.insert(unit.entity_id);
        for (auto row = fleet.begin(); row != fleet.end();) {
            if (std::any_of(ours.begin(), ours.end(), [&](const auto* unit) { return unit->entity_id == row->first; })) { ++row; continue; }
            battle_log.push_back("tick " + std::to_string(now) + ": lost " + row->second.type + " (" + std::to_string(static_cast<int>(row->second.health * 100)) + "% a second before)");
            row = fleet.erase(row);
        }
        for (const auto* unit : ours) {
            const auto now_health = health(*unit);
            if (const auto before = fleet.find(unit->entity_id); tyber(*unit) && before != fleet.end()
                && static_cast<int>(before->second.health * 10) != static_cast<int>(now_health * 10))
                battle_log.push_back("tick " + std::to_string(now) + ": " + type_name(unit->type_id) + " at "
                    + std::to_string(static_cast<int>(now_health * 100)) + "%");
            fleet[unit->entity_id] = {type_name(unit->type_id), now_health};
        }
        for (const auto* enemy : theirs) foes.try_emplace(enemy->entity_id, type_name(enemy->type_id));
        for (auto row = foes.begin(); row != foes.end();) {
            if (battle->unit_state(row->first)) { ++row; continue; }
            battle_log.push_back("tick " + std::to_string(now) + ": enemy lost " + row->second);
            row = foes.erase(row);
        }
        const bool escorted = std::any_of(ours.begin(), ours.end(), [&](const auto* unit) { return !tyber(*unit) && armed(*unit); });
        const auto max_hull = [&](const tt::UnitState& ship) {
            const auto* profile = battle->durability().find(ship.type_id);
            return profile ? metres(profile->max_hull) : 0.0;
        };
        // The escort's toughest armed ship (squadrons aside), and whether Tyber rides a carrier weaker than every armed escort
        // ship of 500 hull or more (Yavin: his shuttle beside the frigate). Such a carrier leaves the fights to the escort (MIS-C9).
        const tt::UnitState* bulwark{};
        for (const auto* unit : ours)
            if (!tyber(*unit) && armed(*unit) && !flight_lead.contains(unit->entity_id) && max_hull(*unit) >= 500.0
                && (!bulwark || max_hull(*unit) > max_hull(*bulwark))) bulwark = unit;
        const auto carried = [&](const tt::UnitState& unit) {
            if (!bulwark || !tyber(unit) || own_ship(unit) || flight_lead.contains(unit.entity_id) || max_hull(unit) <= 0.0) return false;
            return std::none_of(ours.begin(), ours.end(), [&](const auto* other) {
                return !tyber(*other) && armed(*other) && !flight_lead.contains(other->entity_id) && max_hull(*other) >= 500.0
                    && max_hull(*other) <= max_hull(unit);
            });
        };
        // Armed enemy objects that do not move (defence satellites, stations), as the player has seen them.
        for (const auto* enemy : theirs)
            if (armed(*enemy) && !battle->motion().find(enemy->type_id) && !flight_lead.contains(enemy->entity_id)) defences[enemy->entity_id] = enemy->position;
        // A defence still under construction is one too when the objective is the defences: a player kills it before it fires.
        if (defences_first)
            for (const auto* object : pickups)
                if (upper(type_name(object->type_id)).starts_with("UC_")) defences[object->entity_id] = object->position;
        std::erase_if(defences, [&](const auto& row) { return !battle->unit_state(row.first); });
        const auto near_defence = [&](const eawr::sim::math::Vec3& point) {
            return std::any_of(defences.begin(), defences.end(), [&](const auto& row) { return distance(row.second, point) < 2500.0; })
                || std::any_of(dangers.begin(), dangers.end(), [&](const auto& spot) { return distance(spot, point) < 2500.0; });
        };
        const auto& from = (lead ? *lead : *ours.front()).position;
        const bool escort_leads = lead && carried(*lead);
        const auto nearest_enemy = [&](const eawr::sim::math::Vec3& point) {
            const tt::UnitState* best{};
            for (const auto* enemy : theirs) if (!best || distance(enemy->position, point) < distance(best->position, point)) best = enemy;
            return best;
        };
        const auto hostile_object = [&](const eawr::sim::EntityId id) -> const tt::UnitState* {
            for (const auto& unit : units) if (unit.entity_id == id && hostile(unit.owner)) return &unit;
            return nullptr;
        };
        // The place of a type in `priorities`, or its length: of the named kills in view the fleet takes the one listed first
        // (Kuat: the three starbases, then the Falcon), so it does not leave a starbase half done to chase the Falcon (MIS-C5).
        const auto rank = [&](const tt::TypeId type) {
            return std::find(priorities.begin(), priorities.end(), upper(type_name(type))) - priorities.begin();
        };
        // A named kill (`priorities`) the mission marks on the radar with a blip on the unit, wherever it is: the radar shows
        // it, as it shows the player.
        const auto blipped_priority = [&](const std::span<const tt::UnitState> all) -> const tt::UnitState* {
            const tt::UnitState* found{};
            for (const auto& [name, blip] : blips) {
                static_cast<void>(name);
                if (!blip.unit) continue;
                for (const auto& unit : all)
                    if (unit.entity_id == blip.object && hostile(unit.owner) && battle->durability_state(unit.entity_id)
                        && std::find(priorities.begin(), priorities.end(), upper(type_name(unit.type_id))) != priorities.end()) found = &unit;
            }
            return found;
        };
        // The goal: the nearest blip, else the nearest enemy in view (the escort's), else the nearest point of the sweep not yet
        // reached and clear of the defences seen.
        std::optional<eawr::sim::math::Vec3> goal;
        eawr::sim::EntityId goal_object{};
        std::string goal_name;
        for (const auto& [name, blip] : blips) {
            auto at = blip.position;
            if (blip.unit) { const auto live = battle->unit_state(blip.object); if (!live) continue; at = live->position; }
            // When the objective is the defences, a blip just reached leaves the search to the rest of the map for a while.
            if (defences_first && distance(at, from) < 500.0) blips_reached[name] = battle->completed_tick();
            if (const auto seen = blips_reached.find(name); seen != blips_reached.end() && battle->completed_tick() < seen->second + 3000) continue;
            if (!goal || distance(at, from) < distance(*goal, from)) { goal = at; goal_object = blip.unit ? blip.object : eawr::sim::EntityId{}; goal_name = "blip " + name; }
        }
        // A still, unarmed object in view (a data pod on the radar) is something to fly up to and look at, once.
        for (const auto* object : pickups) {
            if (distance(object->position, from) < 200.0) { visited.insert(object->entity_id); continue; }
            if (!goal || (goal_name != "blip" && distance(object->position, from) < distance(*goal, from))) {
                if (goal && goal_name.starts_with("blip")) break;
                goal = object->position; goal_object = object->entity_id; goal_name = "blip-like " + type_name(object->type_id);
            }
        }
        if (!goal && escorted) if (const auto* enemy = nearest_enemy(from)) {
            goal = enemy->position; goal_object = enemy->entity_id; goal_name = type_name(enemy->type_id);
        }
        if (!goal) {
            // An escort that leads searches from its toughest ship; what is left to find when its search runs out is near what
            // the search avoided, so it searches again without avoiding it. A point the searcher gets no nearer to for 900 ticks
            // (something in the way) is as near as it gets (MIS-C9, MIS-C11).
            const auto& searcher = escort_leads ? bulwark->position : from;
            if (sweep.empty()) sweep = sweep_points(*battle, searcher);
            const auto stuck = [&](const eawr::sim::math::Vec3& point) {
                const double apart = distance(point, searcher);
                const auto id = (static_cast<std::uint64_t>(point.x.raw()) << 1) ^ static_cast<std::uint64_t>(point.y.raw());
                if (sweep_progress.target != id || now > sweep_looked + 60) sweep_progress = {id, apart, now};
                else if (apart < sweep_progress.left - 50.0) { sweep_progress.left = apart; sweep_progress.since = now; }
                sweep_looked = now;
                return now >= sweep_progress.since + 900;
            };
            std::erase_if(sweep, [&](const auto& point) {
                return distance(point, from) < 600.0 || distance(point, searcher) < 600.0 || (!sweep_again && near_defence(point));
            });
            if (const auto last = std::min_element(sweep.begin(), sweep.end(), [&](const auto& a, const auto& b) { return distance(a, searcher) < distance(b, searcher); });
                last != sweep.end() && stuck(*last)) sweep.erase(last);
            const auto next = std::min_element(sweep.begin(), sweep.end(), [&](const auto& a, const auto& b) { return distance(a, searcher) < distance(b, searcher); });
            if (next != sweep.end()) { goal = *next; goal_name = "the sweep"; }
            else if (defences_first) { dangers.clear(); sweep.clear(); } // the last guards are still out there: search again
            else if (escort_leads) { sweep.clear(); sweep_again = true; }
        }
        if (!goal) return;
        // A blip on an armed enemy is a target; a blip on anything else (a pick-up, a wreck the enemy owns) is a place to fly to.
        const auto* target = goal_object ? hostile_object(goal_object) : nullptr;
        if (target && !armed(*target)) target = nullptr;
        const bool pick_up = (goal_name.starts_with("blip")) && !target;
        // With an escort, the leader goes for a pick-up only once no armed enemy guards it: until then he fights beside the escort.
        bool guarded = pick_up && (std::any_of(theirs.begin(), theirs.end(), [&](const auto* enemy) {
            return armed(*enemy) && distance(enemy->position, *goal) < 2500.0;
        }) || (defences_first && std::any_of(defences.begin(), defences.end(), [&](const auto& row) { return distance(row.second, *goal) < 2500.0; })));
        // The escort fires together: at the story's named ship when it is in view, else at the enemy nearest the escort's
        // centre, kept until it dies.
        const tt::UnitState* focus{};
        {
            double x = 0, y = 0; int count = 0;
            for (const auto* unit : ours) if (!tyber(*unit) && armed(*unit)) { x += metres(unit->position.x); y += metres(unit->position.y); ++count; }
            if (count > 0) {
                using eawr::sim::math::Fixed;
                const eawr::sim::math::Vec3 centre{Fixed::from_raw(static_cast<std::int64_t>(x / count * Fixed::scale)),
                    Fixed::from_raw(static_cast<std::int64_t>(y / count * Fixed::scale)), from.z};
                for (const auto* enemy : theirs) {
                    if (rank(enemy->type_id) < std::ssize(priorities) && (!focus || rank(enemy->type_id) <= rank(focus->type_id))) focus = enemy;
                }
                // A named kill out of view is hunted through the radar blip the mission puts on it (Kuat: the Falcon's once
                // the Rebels turn), never through its hidden position.
                if (!focus) focus = blipped_priority(units);
                const bool priority = focus != nullptr;
                if (!focus) for (const auto* enemy : theirs) if (enemy->entity_id == focus_target) focus = enemy;
                if (!focus) focus = nearest_enemy(centre);
                // A named kill is hunted wherever it is; any other target only within reach of the escort.
                if (focus && !priority && distance(focus->position, centre) > 6000.0) focus = nullptr;
                // When the objective is the defences, the escort goes for the nearest one it has seen, those that stood at the
                // start (the objective's) before any built since.
                if (defences_first) {
                    const tt::UnitState* cover{};
                    const auto better = [&](const tt::UnitState& one, const tt::UnitState& other) {
                        const bool a = at_start.contains(one.entity_id), b = at_start.contains(other.entity_id);
                        return a != b ? a : distance(one.position, centre) < distance(other.position, centre);
                    };
                    for (const auto& [id, spot] : defences)
                        if (const auto* defence = hostile_object(id); defence && (!cover || better(*defence, *cover))) cover = defence;
                    if (cover) focus = cover;
                }
                focus_target = focus ? focus->entity_id : eawr::sim::EntityId{};
            }
        }
        // When the objective is the defences and the leader has pulled back hurt, the escort first fights whatever comes at him.
        if (defences_first && lead && hurt(*lead)) {
            const tt::UnitState* near{};
            for (const auto* enemy : theirs)
                if (armed(*enemy) && !defences.contains(enemy->entity_id) && distance(enemy->position, lead->position) < 1500.0
                    && (!near || distance(enemy->position, lead->position) < distance(near->position, lead->position))) near = enemy;
            for (const auto* enemy : theirs)
                if (enemy->entity_id == chaser && armed(*enemy) && distance(enemy->position, lead->position) < 2000.0) near = enemy;
            chaser = near ? near->entity_id : eawr::sim::EntityId{};
            if (near) focus = near;
        }
        // When the objective is the defences, the escort fights a ship together around its toughest ship: the others do not
        // go after a ship far from it.
        const tt::UnitState* anchor{};
        if (defences_first) {
            const auto hull = [&](const tt::UnitState& ship) {
                const auto* profile = battle->durability().find(ship.type_id);
                return profile ? metres(profile->max_hull) : 0.0;
            };
            for (const auto* unit : ours) if (!tyber(*unit) && armed(*unit) && (!anchor || hull(*unit) > hull(*anchor))) anchor = unit;
        }
        // When the objective is the defences, the leader stays with the escort while it still has something to fight.
        if (defences_first && focus) guarded = guarded || pick_up;
        // An attack that has not hurt its target for half a minute, as the target's health bar shows while it is in view.
        const auto stalled = [&](const tt::UnitState& enemy) {
            if (progress.target != enemy.entity_id) progress = {enemy.entity_id, std::numeric_limits<double>::max(), now};
            const auto state = battle->durability_state(enemy.entity_id);
            if (state && std::any_of(theirs.begin(), theirs.end(), [&](const auto* other) { return other->entity_id == enemy.entity_id; }))
                if (const double left = metres(state->hull) + metres(state->shields); left < progress.left - 1.0) { progress.left = left; progress.since = now; }
            return now >= progress.since + 900;
        };
        const bool fight_stalled = defences_first && escorted && focus && stalled(*focus);
        // A player with credits builds a defence on each build pad he holds (see `pad_build`), once no armed enemy is within
        // 2500 of it: one built inside the fight draws the Empire's Victory Destroyer to it (MIS-C13).
        if (!pad_build.empty())
            for (const auto& pad : units)
                if (pad.owner == me && upper(type_name(pad.type_id)).ends_with("_PAD")
                    && std::none_of(units.begin(), units.end(), [&](const auto& other) {
                           return other.entity_id != pad.entity_id && other.owner == me && distance(other.position, pad.position) < 60.0 && !battle->motion().find(other.type_id);
                       })
                    && std::none_of(theirs.begin(), theirs.end(), [&](const auto* enemy) {
                           return armed(*enemy) && battle->durability_state(enemy->entity_id) && distance(enemy->position, pad.position) < 2500.0;
                       }))
                    give(*conflict, me, pad, "builds " + pad_build, tt::PadBuildPayload{eawr::battle::type_id(pad_build)});
        reinforce(*battle, *conflict, me, lead ? home[lead->entity_id] : from);
        // While a unit is on an errand the escort clears the way to where it is going; while the unit is still on its route the
        // escort flies with it instead.
        const tt::UnitState* errand_target{};
        const tt::UnitState* errand_unit{};
        for (const auto* unit : ours)
            for (const auto& row : errands)
                if (upper(type_name(unit->type_id)) == row.carrier) {
                    for (const auto& other : units) if (upper(type_name(other.type_id)) == row.destination) errand_target = &other;
                    if (const auto leg = legs.find(unit->entity_id); leg != legs.end() && leg->second < row.route.size()) errand_unit = unit;
                }
        // A ship with an ability aimed at a point (see `area_abilities`) uses it on an enemy in its reach when it is ready. Both of
        // Kessel's reach 350 m or more.
        const auto use_area_ability = [&](const tt::UnitState& unit, const tt::UnitState& enemy) {
            const auto ability = std::find_if(area_abilities.begin(), area_abilities.end(), [&](const auto& row) { return upper(type_name(unit.type_id)) == row.first; });
            auto& ready = ability_ready[unit.entity_id];
            const double apart = distance(enemy.position, unit.position);
            if (ability == area_abilities.end() || now < ready || apart > 340.0 || apart < 30.0) return false;
            ready = now + 1800;
            tt::AbilityPayload aimed{ability->second};
            aimed.position = enemy.position;
            give(*conflict, me, unit, "uses its ability on " + type_name(enemy.type_id), aimed);
            return true;
        };
        if (hold_start && !hold_over) {
            double x = 0, y = 0; int count = 0;
            for (const auto* unit : ours) {
                const auto& start = home.at(unit->entity_id);
                x += metres(start.x); y += metres(start.y); ++count;
            }
            using eawr::sim::math::Fixed;
            const eawr::sim::math::Vec3 post{Fixed::from_raw(static_cast<std::int64_t>(x / std::max(count, 1) * Fixed::scale)),
                Fixed::from_raw(static_cast<std::int64_t>(y / std::max(count, 1) * Fixed::scale)), from.z};
            std::vector<const tt::UnitState*> coming;
            for (const auto* enemy : theirs)
                if (armed(*enemy) && (battle->motion().find(enemy->type_id) || flight_lead.contains(enemy->entity_id))
                    && distance(enemy->position, post) < 3000.0) coming.push_back(enemy);
            if (!coming.empty()) { hold_contact = true; hold_quiet = now; }
            if ((hold_contact && now >= hold_quiet + 1800) || (!hold_contact && now >= 3600) || (hold_limit != 0 && now >= hold_limit)) {
                hold_over = true;
                battle_log.push_back("tick " + std::to_string(now) + ": the fleet leaves its start");
            } else {
                // The fleet fires together, at the ship nearest its start, kept until it dies or goes 1200 or more from the start.
                const tt::UnitState* aim{};
                for (const auto* enemy : coming) if (enemy->entity_id == hold_target && distance(enemy->position, post) < 1200.0) aim = enemy;
                if (!aim) for (const auto* enemy : coming) if (!aim || distance(enemy->position, post) < distance(aim->position, post)) aim = enemy;
                hold_target = aim ? aim->entity_id : eawr::sim::EntityId{};
                for (const auto* unit : ours) {
                    if (aim && use_area_ability(*unit, *aim)) continue;
                    if (aim && distance(aim->position, home.at(unit->entity_id)) >= 1200.0) {
                        give(*conflict, me, *unit, "holds its start", tt::MovePayload{home.at(unit->entity_id)});
                        continue;
                    }
                    if (aim && armed(*unit) && !tyber(*unit)) {
                        const auto ability = std::find_if(fight_abilities.begin(), fight_abilities.end(), [&](const auto& row) { return upper(type_name(unit->type_id)) == row.first; });
                        auto& ready = ability_ready[unit->entity_id];
                        if (ability != fight_abilities.end() && now >= ready && distance(aim->position, unit->position) < 1500.0) {
                            ready = now + 1800;
                            give(*conflict, me, *unit, "switches its ability on", tt::AbilityPayload{ability->second});
                            continue;
                        }
                        give(*conflict, me, *unit, "attacks " + type_name(aim->type_id) + " #" + std::to_string(aim->entity_id) + " from its start",
                            tt::AttackPayload{aim->entity_id});
                        continue;
                    }
                    if (aim && armed(*unit) && distance(aim->position, unit->position) < 1200.0) {
                        give(*conflict, me, *unit, "fires at " + type_name(aim->type_id) + " #" + std::to_string(aim->entity_id) + " from its start",
                            tt::AttackPayload{aim->entity_id});
                        continue;
                    }
                    give(*conflict, me, *unit, "holds its start", tt::MovePayload{home.at(unit->entity_id)});
                }
                return;
            }
        }

        // With `hold_errand` the errand unit flies on only while the next 3,000 m of its route are out of every armed ship's and
        // satellite's reach and three in four of its escort are with it. Until then it waits, or falls back from what reaches it,
        // and the escort clears what holds the way.
        const tt::UnitState* blocker{};
        std::string held;
        bool fall_back = false;
        if (hold_errand && errand_target && battle->economy().bounds)
            for (const auto* unit : ours) {
                const auto row = std::find_if(errands.begin(), errands.end(), [&](const auto& entry) { return upper(type_name(unit->type_id)) == entry.carrier; });
                if (row == errands.end()) continue;
                errand_unit = unit;
                const auto& bounds = *battle->economy().bounds;
                const auto leg = legs.find(unit->entity_id);
                std::vector<std::pair<double, double>> corners{{metres(unit->position.x), metres(unit->position.y)}};
                std::pair<double, double> spot{metres(home.at(unit->entity_id).x), metres(home.at(unit->entity_id).y)};
                for (std::size_t step = 0; step < row->route.size(); ++step) {
                    const auto heading = row->route[step];
                    const bool vertical = heading == Heading::north || heading == Heading::south;
                    auto& axis = vertical ? spot.second : spot.first;
                    if (step == 0) axis = heading == Heading::north ? metres(bounds[3]) - 600.0 : heading == Heading::south ? metres(bounds[1]) + 600.0
                        : heading == Heading::east ? metres(bounds[2]) - 600.0 : metres(bounds[0]) + 600.0;
                    else axis = metres(vertical ? errand_target->position.y : errand_target->position.x);
                    if (step >= (leg == legs.end() ? 0 : leg->second)) corners.push_back(spot);
                }
                corners.emplace_back(metres(errand_target->position.x), metres(errand_target->position.y));
                std::vector<std::pair<double, double>> ahead{corners.front()};
                double flown = 0.0;
                for (std::size_t i = 1; i < corners.size() && flown < 3000.0; ++i) {
                    const double dx = corners[i].first - corners[i - 1].first, dy = corners[i].second - corners[i - 1].second, length = std::hypot(dx, dy);
                    for (double along = 200.0; along <= length && flown < 3000.0; along += 200.0, flown += 200.0)
                        ahead.emplace_back(corners[i - 1].first + dx * along / length, corners[i - 1].second + dy * along / length);
                }
                for (const auto* enemy : theirs) {
                    const auto* profile = battle->durability().find(enemy->type_id);
                    if (enemy == errand_target || !armed(*enemy) || !profile || metres(profile->max_hull) < 500.0) continue;
                    if (distance(enemy->position, unit->position) < 2200.0) fall_back = true;
                    if (std::none_of(ahead.begin(), ahead.end(), [&](const auto& point) {
                            return std::hypot(metres(enemy->position.x) - point.first, metres(enemy->position.y) - point.second) < 2200.0; })) continue;
                    if (!blocker || distance(enemy->position, unit->position) < distance(blocker->position, unit->position)) blocker = enemy;
                }
                int escorts = 0, near = 0;
                for (const auto* other : ours) if (other != unit && !tyber(*other) && armed(*other) && upper(type_name(other->type_id)) != row->destination) {
                    ++escorts;
                    if (distance(other->position, unit->position) < 2500.0) ++near;
                }
                if (blocker) held = type_name(blocker->type_id) + " #" + std::to_string(blocker->entity_id);
                else if (near * 4 < escorts * 3) held = "the escort";
            }
        if (blocker) { focus = blocker; focus_target = blocker->entity_id; }
        for (const auto* unit : ours) {
            // A unit an objective sends to the marked place (see `marked_jobs`) takes the nearest blip as its place, flies there
            // and switches its ability on when it gets there, then stays.
            const auto marked = std::find_if(marked_jobs.begin(), marked_jobs.end(), [&](const auto& row) { return upper(type_name(unit->type_id)) == row.first; });
            if (marked != marked_jobs.end()) {
                auto job = jobs.find(unit->entity_id);
                if (job == jobs.end()) {
                    const std::pair<const std::string, Blip>* nearest{};
                    for (const auto& row : blips)
                        if (!nearest || distance(row.second.position, unit->position) < distance(nearest->second.position, unit->position)) nearest = &row;
                    if (nearest) job = jobs.emplace(unit->entity_id, Job{nearest->first, nearest->second.position}).first;
                }
                if (job != jobs.end()) {
                    if (job->second.done) continue;
                    if (const auto now = battle->completed_tick(); now >= job_report) {
                        job_report = now + 900;
                        const auto at = [](const eawr::sim::math::Vec3& v) {
                            return "(" + std::to_string(static_cast<int>(metres(v.x))) + ", " + std::to_string(static_cast<int>(metres(v.y)))
                                + ", " + std::to_string(static_cast<int>(metres(v.z))) + ")";
                        };
                        battle_log.push_back("tick " + std::to_string(now) + ": " + type_name(unit->type_id) + " at " + at(unit->position)
                            + ", the marked place at " + at(job->second.spot));
                    }
                    const double dx = metres(unit->position.x) - metres(job->second.spot.x), dy = metres(unit->position.y) - metres(job->second.spot.y);
                    if (blips.contains(job->second.blip) && std::sqrt(dx * dx + dy * dy) > 140.0) {
                        give(*conflict, me, *unit, "flies to the marked place", tt::MovePayload{job->second.spot});
                        continue;
                    }
                    give(*conflict, me, *unit, "switches its ability on at the marked place", tt::AbilityPayload{marked->second});
                    job->second.done = true;
                    continue;
                }
            }
            // A unit the objectives name for a job goes and does it (see `errands`), behind the escort while the escort is still
            // on its way there.
            const auto errand = std::find_if(errands.begin(), errands.end(), [&](const auto& row) { return upper(type_name(unit->type_id)) == row.carrier; });
            if (errand != errands.end()) {
                const auto there = std::find_if(units.begin(), units.end(), [&](const auto& other) { return upper(type_name(other.type_id)) == errand->destination; });
                if (there != units.end()) {
                    const tt::UnitState* guard{};
                    for (const auto* other : ours)
                        if (other != unit && !tyber(*other) && armed(*other) && (!guard || distance(other->position, there->position) < distance(guard->position, there->position)))
                            guard = other;
                    // It waits where it started until no armed enemy but the destination itself is near the destination.
                    const bool clear = std::none_of(theirs.begin(), theirs.end(), [&](const auto* enemy) {
                        return enemy->entity_id != there->entity_id && armed(*enemy) && distance(enemy->position, there->position) < 3000.0;
                    });
                    // It is fragile: while anything armed but the destination is close to it, it drops back onto its nearest escort.
                    if (std::any_of(theirs.begin(), theirs.end(), [&](const auto* enemy) {
                            return enemy->entity_id != there->entity_id && armed(*enemy) && distance(enemy->position, unit->position) < 1500.0;
                        })) {
                        const tt::UnitState* cover{};
                        for (const auto* other : ours)
                            if (other != unit && armed(*other) && (!cover || distance(other->position, unit->position) < distance(cover->position, unit->position)))
                                cover = other;
                        if (cover) {
                            give(*conflict, me, *unit, "falls back to " + type_name(cover->type_id), tt::MovePayload{cover->position});
                            continue;
                        }
                    }
                    auto leg = legs.find(unit->entity_id);
                    if (leg == legs.end()) {
                        if (guard && !clear) {
                            give(*conflict, me, *unit, "waits for the way to " + type_name(there->type_id), tt::MovePayload{home.at(unit->entity_id)});
                            continue;
                        }
                        leg = legs.emplace(unit->entity_id, 0).first;
                    }
                    if (!held.empty()) {
                        if (fall_back) give(*conflict, me, *unit, "falls back, the way is held by " + held, tt::MovePayload{home.at(unit->entity_id)});
                        else give(*conflict, me, *unit, "waits on its way for " + held, tt::MovePayload{unit->position});
                        continue;
                    }
                    // The route's legs, each from where the last one ended, 600 m inside the map's edge.
                    const auto& bounds = battle->economy().bounds;
                    using eawr::sim::math::Fixed;
                    const auto margin = Fixed::from_raw(600 * Fixed::scale);
                    auto spot = home.at(unit->entity_id);
                    std::optional<eawr::sim::math::Vec3> next;
                    for (std::size_t step = 0; bounds && step < errand->route.size(); ++step) {
                        const auto heading = errand->route[step];
                        const bool vertical = heading == Heading::north || heading == Heading::south;
                        auto& axis = vertical ? spot.y : spot.x;
                        if (step == 0) {
                            axis = heading == Heading::north ? Fixed::from_raw((*bounds)[3].raw() - margin.raw())
                                : heading == Heading::south ? Fixed::from_raw((*bounds)[1].raw() + margin.raw())
                                : heading == Heading::east ? Fixed::from_raw((*bounds)[2].raw() - margin.raw())
                                : Fixed::from_raw((*bounds)[0].raw() + margin.raw());
                        } else {
                            axis = vertical ? there->position.y : there->position.x;
                        }
                        if (step == leg->second) { next = spot; break; }
                    }
                    if (next && distance(*next, {unit->position.x, unit->position.y, next->z}) < 300.0) { ++leg->second; continue; }
                    if (next) give(*conflict, me, *unit, "flies leg " + std::to_string(leg->second + 1) + " of its way to " + type_name(there->type_id),
                        tt::MovePayload{*next});
                    else give(*conflict, me, *unit, "flies to " + type_name(there->type_id), tt::MovePayload{there->position});
                    continue;
                }
            }
            if (walkthrough) {
                const auto name = upper(type_name(unit->type_id));
                const auto* abilities = battle->abilities().find(unit->type_id);
                const auto charged = battle->ability_state(unit->entity_id);
                const auto use = [&](const tt::AbilityKind kind, const double reach, const auto& payload) {
                    if (!abilities || !charged) return;
                    for (std::size_t k = 0; k < abilities->abilities.size() && k < charged->slots.size(); ++k) {
                        if (abilities->abilities[k].kind != kind) continue;
                        const tt::UnitState* near{};
                        for (const auto* enemy : theirs)
                            if (armed(*enemy) && distance(enemy->position, unit->position) < reach
                                && (!near || distance(enemy->position, unit->position) < distance(near->position, unit->position))) near = enemy;
                        if (focus && distance(focus->position, unit->position) < reach) near = focus;
                        auto& tried = ability_tried[{unit->entity_id, k}];
                        if (!near || charged->slots[k].active || charged->slots[k].ready_tick > now || now < tried) continue;
                        tried = now + 150;
                        battle_log.push_back("tick " + std::to_string(now) + ": " + type_name(unit->type_id) + " uses "
                            + std::to_string(static_cast<int>(kind)) + " on " + type_name(near->type_id));
                        order(*conflict, me, {unit->entity_id}, payload(*near));
                    }
                };
                for (const auto kind : {tt::AbilityKind::blast, tt::AbilityKind::full_salvo, tt::AbilityKind::power_to_weapons})
                    use(kind, 2200.0, [&](const tt::UnitState&) { return tt::CommandPayload{tt::AbilityPayload{kind}}; });
                // Buzz Droids are dropped at a point (WAB-70): the target's position, without the target itself.
                use(tt::AbilityKind::buzz_droids, 1500.0, [](const tt::UnitState& target) {
                    tt::AbilityPayload aimed{tt::AbilityKind::buzz_droids};
                    aimed.position = target.position;
                    return tt::CommandPayload{aimed};
                });
                if (name.starts_with("SKIPRAY")) {
                    const tt::UnitState* ship{};
                    std::uint32_t point = tt::attack_hull;
                    for (const auto* enemy : theirs) {
                        const auto* profile = battle->durability().find(enemy->type_id);
                        const auto state = battle->durability_state(enemy->entity_id);
                        if (!profile || !state || distance(enemy->position, unit->position) > 9000.0) continue;
                        std::optional<std::uint32_t> bay, engine;
                        for (std::size_t i = 0; i < profile->hardpoints.size() && i < state->hardpoints.size(); ++i) {
                            if (!profile->hardpoints[i].destroyable || metres(state->hardpoints[i]) <= 0.0) continue;
                            if (profile->hardpoints[i].role == tt::HardpointRole::fighter_bay && !bay) bay = static_cast<std::uint32_t>(i);
                            if (profile->hardpoints[i].role == tt::HardpointRole::engine && !engine) engine = static_cast<std::uint32_t>(i);
                        }
                        if ((!bay && !engine) || (ship && distance(enemy->position, unit->position) >= distance(ship->position, unit->position))) continue;
                        ship = enemy;
                        point = bay ? *bay : *engine;
                    }
                    if (ship) {
                        give(*conflict, me, *unit, "bombs hardpoint " + std::to_string(point) + " of " + type_name(ship->type_id) + " #"
                            + std::to_string(ship->entity_id), tt::AttackPayload{ship->entity_id, point});
                        continue;
                    }
                }
            }
            const auto prize = std::find_if(prizes.begin(), prizes.end(), [&](const auto& row) { return upper(type_name(unit->type_id)) == row.first; });
            if (prize != prizes.end()) {
                const tt::UnitState* aim{};
                for (const auto* enemy : theirs)
                    if (rank(enemy->type_id) < std::ssize(priorities) && (!aim || rank(enemy->type_id) <= rank(aim->type_id))) aim = enemy;
                if (!aim) aim = blipped_priority(units);
                const auto big = [&](const tt::UnitState& ship) {
                    const auto* profile = battle->durability().find(ship.type_id);
                    return profile && metres(profile->max_hull) >= 500.0;
                };
                if (!aim) for (const auto* enemy : theirs)
                    if (armed(*enemy) && big(*enemy) && (!aim || distance(enemy->position, unit->position) < distance(aim->position, unit->position))) aim = enemy;
                if (aim) {
                    // As a player does: the attack order first (its guns take the target), then the ability on it.
                    const auto suffix = type_name(aim->type_id) + " #" + std::to_string(aim->entity_id);
                    const auto now = battle->completed_tick();
                    auto& last = standing[unit->entity_id];
                    if (last.order != "attacks " + suffix && last.order != "fires at " + suffix)
                        give(*conflict, me, *unit, "attacks " + suffix, tt::AttackPayload{aim->entity_id});
                    else if (last.order == "attacks " + suffix)
                        give(*conflict, me, *unit, "fires at " + suffix, tt::AbilityPayload{prize->second, tt::AbilityAction::activate, aim->entity_id});
                    else if (now >= last.since + 300) {
                        last.since = now;
                        order(*conflict, me, {unit->entity_id}, tt::AbilityPayload{prize->second, tt::AbilityAction::activate, aim->entity_id});
                    }
                }
                continue;
            }
            // The first row whose guarded ship is there.
            const tt::UnitState* ward{};
            for (const auto& row : guards)
                if (!ward && upper(type_name(unit->type_id)) == row.first)
                    for (const auto* other : ours) if (upper(type_name(other->type_id)) == row.second) ward = other;
            if (!ward && !rally_ship.empty() && std::any_of(battle_log.begin(), battle_log.end(), [&](const std::string& line) {
                    return line.ends_with("plot ADD_OBJECTIVE " + rally_objective);
                }))
                for (const auto* other : ours) if (other != unit && upper(type_name(other->type_id)) == rally_ship) ward = other;
            if (ward) {
                const tt::UnitState* near{};
                for (const auto* enemy : theirs)
                    if (armed(*enemy) && distance(enemy->position, ward->position) < 2000.0
                        && (!near || distance(enemy->position, ward->position) < distance(near->position, ward->position))) near = enemy;
                if (near) give(*conflict, me, *unit, "guards " + type_name(ward->type_id) + " from " + type_name(near->type_id) + " #"
                        + std::to_string(near->entity_id), tt::AttackPayload{near->entity_id});
                else if (distance(unit->position, ward->position) > 800.0)
                    give(*conflict, me, *unit, "stays beside " + type_name(ward->type_id), tt::MovePayload{ward->position});
                continue;
            }
            if (tyber(*unit) && carried(*unit)) {
                // Aboard a weak carrier he never fights while the escort is there: he goes for a pick-up no armed enemy guards,
                // leaves the reach of every armed enemy whose weapons reach him (the deepest inside first: behind the escort's
                // toughest ship when that is out of its reach, else straight away from it), and otherwise stays 800 behind that
                // ship, away from the nearest armed enemy. Hurt or not.
                if (pick_up && !guarded && unit == lead) { give(*conflict, me, *unit, "flies to " + goal_name, tt::MovePayload{*goal}); continue; }
                using eawr::sim::math::Fixed;
                const auto toward = [&](const eawr::sim::math::Vec3& at, const double dx, const double dy, const double far) {
                    const double length = std::max(1.0, std::sqrt(dx * dx + dy * dy));
                    return eawr::sim::math::Vec3{Fixed::from_raw(static_cast<std::int64_t>((metres(at.x) + dx / length * far) * Fixed::scale)),
                        Fixed::from_raw(static_cast<std::int64_t>((metres(at.y) + dy / length * far) * Fixed::scale)), at.z};
                };
                const auto reach = [&](const tt::UnitState& enemy) {
                    const auto lead_craft = flight_lead.find(enemy.entity_id);
                    const auto* profile = battle->combat().find(lead_craft == flight_lead.end() ? enemy.type_id : lead_craft->second.type_id);
                    double far = 0.0;
                    for (const auto& weapon : profile->weapons) far = std::max(far, metres(weapon.range));
                    return far + 300.0;
                };
                const tt::UnitState* threat{};
                double deepest = 0.0;
                for (const auto* enemy : theirs)
                    if (armed(*enemy)) if (const double inside = reach(*enemy) - distance(enemy->position, unit->position); inside > deepest) { deepest = inside; threat = enemy; }
                if (threat) {
                    const auto shelter = toward(bulwark->position, metres(bulwark->position.x) - metres(threat->position.x),
                        metres(bulwark->position.y) - metres(threat->position.y), 800.0);
                    if (distance(shelter, threat->position) > reach(*threat))
                        give(*conflict, me, *unit, "shelters behind " + type_name(bulwark->type_id) + " from " + type_name(threat->type_id), tt::MovePayload{shelter});
                    else
                        give(*conflict, me, *unit, "keeps clear of " + type_name(threat->type_id), tt::MovePayload{toward(unit->position,
                            metres(unit->position.x) - metres(threat->position.x), metres(unit->position.y) - metres(threat->position.y), 2000.0)});
                    continue;
                }
                const tt::UnitState* near{};
                for (const auto* enemy : theirs)
                    if (armed(*enemy) && (!near || distance(enemy->position, bulwark->position) < distance(near->position, bulwark->position))) near = enemy;
                const auto& side = near ? near->position : home.at(unit->entity_id);
                const auto spot = near ? toward(bulwark->position, metres(bulwark->position.x) - metres(side.x), metres(bulwark->position.y) - metres(side.y), 800.0)
                                       : beside(bulwark->position, side, 800.0);
                if (distance(spot, unit->position) > 300.0)
                    give(*conflict, me, *unit, "stays behind " + type_name(bulwark->type_id), tt::MovePayload{spot});
                continue;
            }
            if (tyber(*unit)) {
                // Tyber has to live. Alone, he attacks only the target the mission marks, keeps clear of armed enemies that close
                // in (unless a pick-up is right there) and otherwise goes about the pick-ups and the search. With an escort, he
                // fights beside it while in good shape and pulls back to where he started when hurt.
                if (!escorted) {
                    if (target && armed(*unit)) { give(*conflict, me, *unit, "attacks " + goal_name, tt::AttackPayload{target->entity_id}); continue; }
                    // When the objective is the defences, alone he takes the nearest one on while his shield holds and no other
                    // armed enemy is near, and backs off to where he started while it recharges. With the defences gone he
                    // takes on the last ship in view the same way. An attack that does nothing he flies again from further out.
                    if (defences_first && armed(*unit)) {
                        const tt::UnitState* prey{};
                        for (const auto& [id, spot] : defences)
                            if (const auto* live = hostile_object(id); live && (!prey || distance(spot, unit->position) < distance(prey->position, unit->position)))
                                prey = live;
                        if (!prey)
                            if (const auto* enemy = nearest_enemy(unit->position); enemy && armed(*enemy)) prey = enemy;
                        const bool pressed = std::any_of(theirs.begin(), theirs.end(), [&](const auto* enemy) {
                            return armed(*enemy) && enemy != prey && !defences.contains(enemy->entity_id) && distance(enemy->position, unit->position) < 1500.0;
                        });
                        if (prey && !pressed) {
                            auto& charging = recharging[unit->entity_id];
                            if (shield_share(*unit) < 0.3) charging = true;
                            else if (shield_share(*unit) > 0.9) charging = false;
                            const bool again = stalled(*prey);
                            if (charging) give(*conflict, me, *unit, "lets his shield recharge", tt::MovePayload{home.at(unit->entity_id)});
                            else if (again && distance(prey->position, unit->position) < 1400.0)
                                give(*conflict, me, *unit, "flies out for another run", tt::MovePayload{beside(prey->position, unit->position, 1600.0)});
                            else {
                                if (again) progress.since = now;
                                give(*conflict, me, *unit, "attacks " + type_name(prey->type_id) + " #" + std::to_string(prey->entity_id),
                                    tt::AttackPayload{prey->entity_id});
                            }
                            continue;
                        }
                    }
                    const auto* threat = nearest_enemy(unit->position);
                    const bool close_pick_up = pick_up && distance(*goal, unit->position) < 800.0;
                    // A ship no tougher than his own he fights while he is in good shape; anything bigger he keeps clear of.
                    const auto toughness = [&](const tt::UnitState& ship) {
                        const auto* profile = battle->durability().find(ship.type_id);
                        return profile ? metres(profile->max_hull) : 0.0;
                    };
                    if (threat && armed(*threat) && armed(*unit) && distance(threat->position, unit->position) < 1800.0
                        && toughness(*threat) <= toughness(*unit) && health(*unit) >= 0.6) {
                        give(*conflict, me, *unit, "fights " + type_name(threat->type_id) + " #" + std::to_string(threat->entity_id),
                            tt::AttackPayload{threat->entity_id});
                        continue;
                    }
                    if (threat && armed(*threat) && distance(threat->position, unit->position) < 1800.0 && !close_pick_up) {
                        const double dx = metres(unit->position.x) - metres(threat->position.x), dy = metres(unit->position.y) - metres(threat->position.y);
                        const double length = std::max(1.0, std::sqrt(dx * dx + dy * dy));
                        using eawr::sim::math::Fixed;
                        const eawr::sim::math::Vec3 away{Fixed::from_raw(static_cast<std::int64_t>((metres(unit->position.x) + dx / length * 2000.0) * Fixed::scale)),
                            Fixed::from_raw(static_cast<std::int64_t>((metres(unit->position.y) + dy / length * 2000.0) * Fixed::scale)), unit->position.z};
                        if (std::none_of(dangers.begin(), dangers.end(), [&](const auto& spot) { return distance(spot, threat->position) < 1000.0; }))
                            dangers.push_back(threat->position);
                        sweep.clear(); // searched again around the danger
                        give(*conflict, me, *unit, "keeps clear of " + type_name(threat->type_id), tt::MovePayload{away});
                        continue;
                    }
                    give(*conflict, me, *unit, "flies to " + goal_name, tt::MovePayload{*goal});
                    continue;
                }
                // His hull does not come back, so a hurt leader with an escort, when the objective is not the defences, stays back
                // only while an armed enemy is within 2,500 of him, and goes on with the escort once none is within 3,500.
                bool held = true;
                if (armed(*unit) && !defences_first) {
                    const auto within = [&](const double reach) {
                        return std::any_of(theirs.begin(), theirs.end(), [&](const auto* enemy) { return armed(*enemy) && distance(enemy->position, unit->position) < reach; });
                    };
                    auto& shelter = sheltering[unit->entity_id];
                    if (within(2500.0)) shelter = true;
                    else if (!within(3500.0)) shelter = false;
                    held = shelter;
                }
                if (!armed(*unit) || (hurt(*unit) && held)) {
                    if (pick_up && !guarded && unit == lead) give(*conflict, me, *unit, "flies to " + goal_name, tt::MovePayload{*goal});
                    else if (defences_first) {
                        // He turns his ability on a ship that has caught him, and keeps the escort's toughest ship between him
                        // and the fight.
                        const tt::UnitState* close{};
                        for (const auto* enemy : theirs)
                            if (armed(*enemy) && !defences.contains(enemy->entity_id) && (!close || distance(enemy->position, unit->position) < distance(close->position, unit->position))) close = enemy;
                        if (!close || !use_area_ability(*unit, *close)) {
                            if (anchor && health(*anchor) > 0.3)
                                give(*conflict, me, *unit, "pulls back behind " + type_name(anchor->type_id),
                                    tt::MovePayload{beside(anchor->position, home.at(unit->entity_id), 500.0)});
                            else give(*conflict, me, *unit, "pulls back", tt::MovePayload{home.at(unit->entity_id)});
                        }
                    } else if (shield_rest) {
                        const tt::UnitState* cover{};
                        for (const auto* other : ours)
                            if (!tyber(*other) && armed(*other) && health(*other) > 0.3) {
                                const auto* profile = battle->durability().find(other->type_id);
                                const auto* best = cover ? battle->durability().find(cover->type_id) : nullptr;
                                if (profile && (!best || metres(profile->max_hull) > metres(best->max_hull))) cover = other;
                            }
                        if (cover)
                            give(*conflict, me, *unit, "pulls back behind " + type_name(cover->type_id),
                                tt::MovePayload{beside(cover->position, home.at(unit->entity_id), 800.0)});
                        else give(*conflict, me, *unit, "pulls back", tt::MovePayload{home.at(unit->entity_id)});
                    } else give(*conflict, me, *unit, "pulls back", tt::MovePayload{home.at(unit->entity_id)});
                    continue;
                }
                if (pick_up && !guarded && unit == lead) { give(*conflict, me, *unit, "flies to " + goal_name, tt::MovePayload{*goal}); continue; }
            }
            if (escort_shield_rest && defences_first && armed(*unit) && !tyber(*unit))
                if (const auto* profile = battle->durability().find(unit->type_id);
                    profile && metres(profile->max_hull) >= 500.0 && profile->max_shields > eawr::sim::math::Fixed{}) {
                    auto& rest = escort_resting[unit->entity_id];
                    if (shield_share(*unit) < 0.2) rest = true;
                    else if (shield_share(*unit) > 0.8) rest = false;
                    if (rest) {
                        give(*conflict, me, *unit, "pulls back while its shield recharges", tt::MovePayload{home.at(unit->entity_id)});
                        continue;
                    }
                }
            // While the way is being cleared the gunships stay with the errand unit and shoot what comes at it.
            if (blocker && errand_unit && upper(type_name(unit->type_id)) == "CRUSADER_GUNSHIP") {
                if (const auto* near = nearest_enemy(errand_unit->position); near && distance(near->position, errand_unit->position) < 2000.0) {
                    give(*conflict, me, *unit, "covers " + type_name(errand_unit->type_id) + " from " + type_name(near->type_id) + " #" + std::to_string(near->entity_id),
                        tt::AttackPayload{near->entity_id});
                    continue;
                }
                give(*conflict, me, *unit, "stays with " + type_name(errand_unit->type_id), tt::AttackMovePayload{errand_unit->position, {}});
                continue;
            }
            if (!blocker && errand_unit && (!focus || distance(focus->position, errand_unit->position) > 1500.0)) {
                // Re-aimed at the escorted unit every 150 ticks as it moves on.
                const auto what = "escorts " + type_name(errand_unit->type_id);
                const auto now = battle->completed_tick();
                if (auto& last = standing[unit->entity_id]; last.order == what && now >= last.since + 150) {
                    last.since = now;
                    order(*conflict, me, {unit->entity_id}, tt::AttackMovePayload{errand_unit->position, {}});
                    continue;
                }
                give(*conflict, me, *unit, what, tt::AttackMovePayload{errand_unit->position, {}});
                continue;
            }
            if (!blocker && errand_target && (!focus || distance(focus->position, unit->position) > 1500.0)) {
                give(*conflict, me, *unit, "pushes towards " + type_name(errand_target->type_id), tt::AttackMovePayload{errand_target->position, {}});
                continue;
            }
            if (anchor && unit != anchor && focus && !fight_stalled && !defences.contains(focus->entity_id) && distance(focus->position, anchor->position) > 1200.0) {
                give(*conflict, me, *unit, "keeps with " + type_name(anchor->type_id), tt::MovePayload{anchor->position});
                continue;
            }
            if (defences_first && focus && defences.contains(focus->entity_id)) {
                const auto reach = [&](const tt::TypeId type) {
                    const auto* profile = battle->combat().find(type);
                    return profile && profile->max_attack_distance ? metres(*profile->max_attack_distance) : 0.0;
                };
                const double mine = reach(unit->type_id), theirs_reach = reach(focus->type_id), apart = distance(focus->position, unit->position);
                // The leader, outranged by a defence, waits outside its reach while the escort takes it.
                if (tyber(*unit) && theirs_reach > 0.0 && mine <= theirs_reach) {
                    if (apart < theirs_reach + 150.0) {
                        give(*conflict, me, *unit, "keeps out of reach of " + type_name(focus->type_id),
                            tt::MovePayload{beside(focus->position, unit->position, theirs_reach + 300.0)});
                    } else
                        give(*conflict, me, *unit, "waits out of reach of " + type_name(focus->type_id), tt::MovePayload{unit->position});
                    continue;
                }
            }
            if (fight_stalled && defences.contains(focus->entity_id) && !tyber(*unit) && battle->durability().find(unit->type_id)
                && distance(focus->position, unit->position) > 900.0) {
                // A ship whose attack on a defence does nothing from where it stands closes in.
                give(*conflict, me, *unit, "closes on " + type_name(focus->type_id), tt::MovePayload{beside(focus->position, unit->position, 800.0)});
                continue;
            }
            if (focus && distance(focus->position, unit->position) < 1500.0) {
                // A ship with a defensive ability switches it on in the escort's fight when it is ready.
                const auto ability = std::find_if(fight_abilities.begin(), fight_abilities.end(), [&](const auto& row) { return upper(type_name(unit->type_id)) == row.first; });
                auto& ready = ability_ready[unit->entity_id];
                if (ability != fight_abilities.end() && now >= ready) {
                    ready = now + 1800;
                    give(*conflict, me, *unit, "switches its ability on", tt::AbilityPayload{ability->second});
                    continue;
                }
            }
            if (focus && !defences.contains(focus->entity_id) && use_area_ability(*unit, *focus)) continue;
            if (focus) {
                // A story's named ship is taken apart weapons first: its first weapon hardpoint still standing, then the hull.
                std::uint32_t point = tt::attack_hull;
                if (std::find(priorities.begin(), priorities.end(), upper(type_name(focus->type_id))) != priorities.end())
                    if (const auto live = battle->snapshot())
                        for (const auto& instance : live->instances())
                            if (instance.entity_id == focus->entity_id && instance.durability) {
                                const auto& points = instance.durability->hardpoints;
                                for (std::uint32_t i = 0; i < points.size(); ++i)
                                    if (points[i].role == tt::HardpointRole::weapon && points[i].enabled) { point = i; break; }
                            }
                give(*conflict, me, *unit, "attacks " + type_name(focus->type_id) + " #" + std::to_string(focus->entity_id)
                        + (point == tt::attack_hull ? std::string{} : " hardpoint " + std::to_string(point)), tt::AttackPayload{focus->entity_id, point});
                continue;
            }
            if (const auto* enemy = nearest_enemy(unit->position); enemy && distance(enemy->position, unit->position) < 2500.0) {
                give(*conflict, me, *unit, "attacks " + type_name(enemy->type_id) + " #" + std::to_string(enemy->entity_id), tt::AttackPayload{enemy->entity_id});
                continue;
            }
            if (target) give(*conflict, me, *unit, "attacks " + goal_name, tt::AttackPayload{target->entity_id});
            else if (lead && unit != lead && !escort_leads) give(*conflict, me, *unit, "escorts Tyber Zann", tt::GuardPayload{{}, lead->entity_id});
            else give(*conflict, me, *unit, "attack-moves to " + goal_name, tt::AttackMovePayload{*goal, {}});
        }
    }
    // Ships waiting in the reinforcement pool come in, one a second, at the first free point found around `near`.
    void reinforce(const tt::TacticalSession& battle, const cp::ConflictRecord& conflict, const tt::PlayerId me, const eawr::sim::math::Vec3& near) {
        const auto ledgers = battle.ledgers();
        const auto ledger = std::find_if(ledgers.begin(), ledgers.end(), [&](const auto& row) { return row.player == me; });
        if (ledger == ledgers.end() || ledger->pool.empty() || battle.completed_tick() < next_reinforcement) return;
        // A ship that did not come in (no room under the population cap yet) is asked for again ten seconds later.
        const bool came = pool_before == 0 || ledger->pool.size() < pool_before;
        pool_before = ledger->pool.size();
        next_reinforcement = battle.completed_tick() + (came ? 60 : 300);
        const auto type = ledger->pool.front();
        const auto token = ledger->pool_tokens.empty() ? std::uint64_t{} : ledger->pool_tokens.front();
        using eawr::sim::math::Fixed;
        for (const double ring : {600.0, 1200.0, 1800.0})
            for (int step = 0; step < 8; ++step) {
                const double angle = step * 3.14159265358979 / 4.0;
                const eawr::sim::math::Vec3 point{Fixed::from_raw(static_cast<std::int64_t>((metres(near.x) + ring * std::cos(angle)) * Fixed::scale)),
                    Fixed::from_raw(static_cast<std::int64_t>((metres(near.y) + ring * std::sin(angle)) * Fixed::scale)), near.z};
                const auto valid = battle.reinforcement_point(me, type, point);
                if (!valid || !valid.value()) continue;
                battle_log.push_back("tick " + std::to_string(battle.completed_tick()) + ": brings in " + type_name(type));
                order(conflict, me, {}, tt::ReinforcePayload{type, point, token, {}});
                return;
            }
    }
    // A player's search of the map: a six-by-six grid over the fog map's extent (or around the fleet without one).
    static std::vector<eawr::sim::math::Vec3> sweep_points(const tt::TacticalSession& battle, const eawr::sim::math::Vec3& from) {
        using eawr::sim::math::Fixed;
        double left = metres(from.x) - 8000.0, top = metres(from.y) + 8000.0, width = 16000.0, height = 16000.0;
        if (const auto* fog = battle.fog_cells()) {
            const auto& rules = fog->rules();
            left = metres(rules.map_left); top = metres(rules.map_top);
            width = metres(rules.cell_size) * rules.cells_wide; height = metres(rules.cell_size) * rules.cells_tall;
        }
        std::vector<eawr::sim::math::Vec3> points;
        for (int row = 0; row < 6; ++row)
            for (int column = 0; column < 6; ++column) {
                const auto x = left + width * (column * 2 + 1) / 12.0, y = top - height * (row * 2 + 1) / 12.0;
                points.push_back({Fixed::from_raw(static_cast<std::int64_t>(x * Fixed::scale)), Fixed::from_raw(static_cast<std::int64_t>(y * Fixed::scale)), from.z});
            }
        return points;
    }
    [[nodiscard]] std::shared_ptr<const gc::GalacticSnapshot> snapshot() const { return game.galaxy().snapshot(); }
    [[nodiscard]] bool reached(std::string_view name) const { return game.story_engine()->triggered(plot, name); }
    [[nodiscard]] std::uint64_t line_ticks(const std::string& event) {
        if (const auto known = speech_ticks.find(event); known != speech_ticks.end()) return known->second;
        std::uint64_t ticks = unread_speech_ticks;
        if (files) {
            if (speech_table.empty()) speech_table = speech_files(*files);
            if (const auto file = speech_table.find(event); file != speech_table.end()) {
                std::string path = "data/audio/speech/english/";
                for (const char c : file->second) path.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
                if (const auto bytes = files->open(path)) {
                    auto seconds = wave_seconds(bytes.value());
                    if (!seconds) seconds = mpeg_audio_seconds(bytes.value());
                    if (seconds) ticks = static_cast<std::uint64_t>(std::ceil(*seconds * tt::logical_frames_per_second));
                }
            }
        }
        speech_ticks.emplace(event, ticks);
        return ticks;
    }
    void step() {
        if (const auto& lines = game.story_engine()->speech().lines; !lines.empty()) submit(gc::StorySpeechDone{lines.front().line});
        // WST-121: a story battle's own lines, each heard for as long as its speech file plays.
        if (const auto* speech = game.battle_story_speech(); speech && !speech->lines.empty() && game.conflict()) {
            const auto& front = speech->lines.front();
            if (front.line != battle_line) { battle_line = front.line; battle_line_until = game.completed_tick() + line_ticks(front.name); }
            else if (game.completed_tick() >= battle_line_until && battle_line_reported != front.line) {
                battle_line_reported = front.line;
                submit(gc::StoryBattleSpeechDone{game.conflict()->id, front.line});
            }
        }
        if (const auto pending = game.pending_conflict_view(seat); pending && pending->choice_ready && pending->conflict.id != answered) {
            answered = pending->conflict.id;
            battles.push_back("battle at planet " + std::to_string(pending->conflict.planet) + (pending->arbitration.forced_tactical ? " (forced)" : ""));
            submit(gc::BattleChoice{answered, pending->arbitration.forced_tactical});
        }
        if (const auto hold = game.battle_summary_hold(); hold && hold != acknowledged) {
            acknowledged = hold;
            submit(gc::BattleSummaryAcknowledge{hold});
        }
        // WST-123: a land corruption mission waits behind its banner; the player presses Begin.
        if (const auto* land = game.pending_land_mission(); land && land->request != begun) {
            begun = land->request;
            battles.push_back("land mission at planet " + std::to_string(land->planet) + " (Begin)");
            submit(gc::StoryLandMissionBegin{begun});
        }
        fly();
        const auto tick = must(game.step(executor));
        watch(tick);
        if (on_tick) on_tick();
        std::vector<std::string> original; // this tick's battle script errors the original raises too
        for (const auto& row : tick.battle_scripts) {
            auto& previous = last_script_note[{row.instance, row.thread}];
            if (original_raises_too(previous, row.message)) original.push_back(row.message);
            previous = row.message;
        }
        const auto theirs_too = [&](const std::string& message) {
            return std::any_of(original.begin(), original.end(), [&](const auto& text) { return message.find(text) != std::string::npos; });
        };
        for (const auto& row : tick.diagnostics)
            if (row.severity == eawr::core::Severity::error && !theirs_too(row.message)
                && std::find(problems.begin(), problems.end(), row.message) == problems.end())
                problems.push_back(row.message);
        const auto battle_tick = [&] { return "tick " + std::to_string(game.battle() ? game.battle()->completed_tick() : 0) + ": "; };
        for (const auto& row : tick.battle_scripts) { // a script error stops its thread: the mission would stall
            if (row.code == eawr::script::authoritative::codes::script_error && !theirs_too(row.message)
                && std::find(problems.begin(), problems.end(), row.message) == problems.end())
                problems.push_back(row.message);
            if (std::find(battle_notes.begin(), battle_notes.end(), row.message) == battle_notes.end()) {
                battle_notes.push_back(row.message);
                battle_log.push_back(battle_tick() + "script note: " + row.message);
            }
        }
        for (const auto& row : tick.story_triggers)
            if (row.outcome.starts_with("refused") && row.outcome.find("no live owner yet") == std::string::npos)
                refused.push_back(row.subplot + " / " + row.event + ": " + row.outcome);
        if (tick.galaxy) for (const auto& event : tick.galaxy->events())
            if (event.kind == gc::GalacticEventKind::command_rejected && event.producer == seat)
            {
                refused.push_back("order at tick " + std::to_string(event.tick) + ": " + std::string(gc::to_string(event.reason))
                    + " subject=" + std::to_string(event.subject));
                if (event.reason == gc::GalacticRejectReason::insufficient_credits) unpaid.push_back(event.subject);
            }
        for (const auto& command : tick.battle_presentation)
            if (command.verb == cp::verb_story_presentation && !command.arguments.empty())
                if (const auto* type = std::get_if<std::string>(&command.arguments[0].data)) {
                    presented.push_back(*type);
                    const auto* first = command.arguments.size() > 1 ? std::get_if<std::string>(&command.arguments[1].data) : nullptr;
                    battle_log.push_back(battle_tick() + "plot " + *type + (first && !first->empty() ? " " + *first : ""));
                }
        if (game.battle()) ++battle_ticks;
        if (tick.result) result = tick.result;
    }
    template <class Done> bool until(Done done, int limit, const std::string& what) {
        for (int i = 0; i < limit && !done(); ++i) step();
        const bool ok = done();
        expect(ok, "the walk reaches: " + what);
        if (!ok) std::cerr << "  stopped at tick " << game.completed_tick() << '\n';
        return ok;
    }
    bool event(std::string_view name, int limit = 20000) { return until([&] { return reached(name); }, limit, std::string(name)); }
    [[nodiscard]] std::optional<eawr::testing::galactic::HeroPlace> place(std::string_view type) const {
        return find_hero_place(*snapshot(), player, types.at(std::string(type)));
    }
    // Where the player's objects of `type` are: each one's fleet, or the object a player drags off a planet's surface.
    struct Holder { eawr::sim::EntityId id{}; bool fleet{}, transit{}; gc::PlanetId planet{}; };
    [[nodiscard]] std::vector<Holder> holders(std::string_view type) const {
        const auto now = snapshot();
        const auto actors = now->actor_records();
        const auto fleets = now->fleets();
        const auto planet_ids = now->planets();
        std::vector<Holder> result;
        for (const auto& actor : actors) {
            const auto wanted = types.at(std::string(type));
            if (actor.dead || actor.delete_pending || actor.owner != player || (actor.original_type != wanted && actor.current_type != wanted)) continue;
            auto id = actor.id;
            for (std::size_t hops = 0; id && hops <= actors.size(); ++hops) {
                const auto row = std::find_if(actors.begin(), actors.end(), [&](const auto& other) { return other.id == id; });
                if (row == actors.end()) break;
                const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& other) { return other.id == row->container; });
                Holder holder;
                if (fleet != fleets.end()) holder = {fleet->id, true, fleet->motion.transit.has_value(), fleet->orbit};
                else if (std::any_of(planet_ids.begin(), planet_ids.end(), [&](const auto& planet) { return planet.id == row->container; }))
                    holder = {id, false, false, row->container};
                else { id = row->container; continue; }
                if (std::none_of(result.begin(), result.end(), [&](const auto& seen) { return seen.id == holder.id; })) result.push_back(holder);
                break;
            }
        }
        return result;
    }
    // The Saboteur's sabotage of `structure` at the planet it orbits, through the sabotage menu.
    bool sabotage(std::string_view planet_name, std::string_view structure) {
        const auto planet = planets.at(std::string(planet_name));
        const auto where = place("Underworld_Saboteur");
        const auto& host = game.galaxy().setup().ability_host;
        if (!where || !host) return false;
        const auto tile = view::ability_drop_candidate(*snapshot(), player, where->dragged, *host, {}, planet);
        expect(tile.has_value(), "the Saboteur shows an action tile at " + std::string(planet_name));
        if (!tile) return false;
        submit(gc::PrepareGalacticAbility{tile->actor, planet, gc::AbilityKind::structure_sabotage});
        std::shared_ptr<const gc::GalacticSnapshot> held;
        const gc::HeroActionMenus* menu{};
        if (!until([&] { held = snapshot(); menu = held->hero_action_menus(); return menu && menu->planet == planet && menu->sabotage; },
                120, "the sabotage menu at " + std::string(planet_name))) return false;
        for (const auto& choice : *menu->sabotage)
            if (choice.structure_type == types.at(std::string(structure)) && choice.live_prepared) {
                if (!choice.affordable && !afford(static_cast<double>(choice.price.raw()) / static_cast<double>(1 << 24))) return false;
                submit(gc::ExecutePreparedAbility{*choice.live_prepared});
                return true;
            }
        expect(false, "the sabotage menu offers " + std::string(structure));
        return false;
    }
    // Tyber Zann opens the black market at the planet he orbits and buys `item`.
    bool buy(std::string_view planet_name, std::string_view item) {
        if (!afford(3000)) return false;
        const auto planet = planets.at(std::string(planet_name));
        eawr::sim::EntityId buyer{};
        for (const auto& actor : snapshot()->actor_records())
            if (!actor.dead && actor.owner == player && actor.original_type == types.at("Tyber_Zann_Passenger")) buyer = actor.id;
        submit(gc::PrepareBlackMarket{buyer, planet});
        std::shared_ptr<const gc::GalacticSnapshot> held;
        const gc::ObservedBlackMarketMenu* menu{};
        if (!until([&] {
                held = snapshot(); menu = nullptr;
                for (const auto& row : held->black_market_menus()) if (row.planet == planet) menu = &row;
                return menu != nullptr;
            }, 120, "the black market at " + std::string(planet_name))) return false;
        const auto named = std::find(market_items.begin(), market_items.end(), item);
        const auto id = static_cast<std::uint32_t>(named - market_items.begin()) + 1;
        for (const auto& offer : menu->offers)
            if (named != market_items.end() && offer.item == id) { submit(gc::BuyBlackMarket{menu->buyer, offer.index}); return true; }
        expect(false, "the black market offers " + std::string(item));
        return false;
    }
    // The heroes of `types` in one fleet at `planet`: each goes there, then their fleets merge into the first one's.
    bool gather(const std::vector<std::string_view>& group, std::string_view planet_name) {
        expect(!group.empty(), "there are ships to gather at " + std::string(planet_name));
        if (group.empty()) return false;
        for (const auto type : group) if (!send(type, planet_name)) return false;
        const auto first = holders(group.front());
        expect(!first.empty(), std::string(group.front()) + " is still on the map when the fleet gathers at " + std::string(planet_name));
        if (first.empty()) return false;
        const auto target = first.front().id;
        for (const auto type : group)
            for (const auto& holder : holders(type)) if (holder.id != target) submit(gc::MergeFleets{holder.id, target});
        if (!until([&] {
                return std::all_of(group.begin(), group.end(), [&](const auto type) {
                    const auto at = holders(type);
                    return at.size() == 1 && at.front().id == target;
                });
            }, 300, "the heroes share one fleet")) return false;
        // Alone: whatever else is in that fleet (the ships that came back from a battle with a hero) is dragged out into a
        // fleet of its own, as a story entry that names its units takes only those.
        const auto others = [&] {
            const auto now = snapshot();
            const auto actors = now->actor_records();
            const auto fleets = now->fleets();
            const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == target; });
            std::vector<gc::FleetMemberRef> rest;
            if (fleet == fleets.end()) return rest;
            std::set<eawr::sim::EntityId> kept;
            for (const auto& actor : actors) {
                if (actor.dead || actor.owner != player || std::none_of(group.begin(), group.end(), [&](const auto type) {
                        return actor.original_type == types.at(std::string(type)) || actor.current_type == types.at(std::string(type)); }))
                    continue;
                auto id = actor.id;
                for (std::size_t hops = 0; id && hops <= actors.size(); ++hops) {
                    const auto row = std::find_if(actors.begin(), actors.end(), [&](const auto& other) { return other.id == id; });
                    if (row == actors.end()) break;
                    if (row->container == target) { kept.insert(id); break; }
                    id = row->container;
                }
            }
            for (const auto& member : fleet->members) if (!kept.contains(member.id)) rest.push_back({target, member.id});
            return rest;
        };
        if (const auto rest = others(); !rest.empty()) submit(gc::TransferFleetMembers{rest, 0, 1});
        return until([&] { return others().empty(); }, 300, "the heroes are alone in their fleet");
    }
    [[nodiscard]] gc::corruption_fixture::Type corruption(std::string_view planet_name) const {
        const auto now = snapshot();
        if (const auto* state = now->economy_corruption())
            for (const auto& row : state->planets) if (row.planet == planets.at(std::string(planet_name))) return row.corruption;
        return gc::corruption_fixture::Type::none;
    }
    [[nodiscard]] std::string planet_name(const gc::PlanetId id) const {
        for (const auto& [name, planet] : planets) if (planet == id) return name;
        return {};
    }
    // The walk spends faster than a player would: before a purchase it waits, as a player does, for the credits.
    [[nodiscard]] double credits() const {
        if (const auto& economy = snapshot()->player_economy())
            for (const auto& row : economy->players) if (row.player == player) return row.credits.raw() / static_cast<double>(1 << 24);
        return 0.0;
    }
    bool afford(const double amount) { return until([&] { return credits() >= amount; }, 60000, std::to_string(static_cast<int>(amount)) + " credits"); }
    // The walkthrough upgrades every station fully: at each planet the player builds at, every station level its menu sells,
    // each one waiting for the credits as a player does, until no planet's menu sells one.
    bool upgrade_stations() {
        for (int round = 0; round < 200; ++round) {
            bool busy = false;
            for (const auto& [name, planet] : planets) {
                const auto now = snapshot();
                for (const auto& row : now->production_offers_for(planet)) {
                    if (row.domain != gc::ProductionDomain::space || row.kind != gc::ProductionKind::starbase) continue;
                    if (row.already_in_production || row.admission == gc::ProductionAdmission::credits) busy = true;
                    if (row.admission != gc::ProductionAdmission::allowed || row.already_in_production) continue;
                    submit(gc::ProductionCommand{planet, row.type, gc::ProductionAction::buy, row.domain});
                    busy = true;
                }
            }
            if (!busy) return true;
            for (int i = 0; i < 450; ++i) step();
        }
        expect(false, "every station reaches the highest level its menu sells");
        return false;
    }
    // Then the walkthrough's fleet: Vengeances escorted by Crusaders, two to one, wherever a menu sells them, until the
    // population is full (three orders in a row that no menu admits).
    bool build_fleet(const std::vector<std::string>& order = {"Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship"}) {
        const auto queued = [&] {
            for (const auto& [name, planet] : planets) {
                const auto now = snapshot();
                for (const auto& row : now->production_offers_for(planet))
                    if (row.already_in_production && std::any_of(order.begin(), order.end(), [&](const auto& type) { return types.at(type) == row.type; }))
                        return true;
            }
            return false;
        };
        std::size_t misses = 0;
        for (std::size_t round = 0; round < 90 && misses < order.size(); ++round) {
            const auto type = types.at(order[round % order.size()]);
            bool bought = false;
            for (const auto& [name, planet] : planets) {
                auto now = snapshot();
                for (const auto& row : now->production_offers_for(planet))
                    if (row.type == type && row.domain == gc::ProductionDomain::space && row.admission == gc::ProductionAdmission::credits
                        && row.population_fits && row.price) {
                        if (!afford(static_cast<double>(row.price->raw()) / static_cast<double>(eawr::sim::math::Fixed::scale))) return false;
                        now = snapshot();
                        break;
                    }
                for (const auto& row : now->production_offers_for(planet))
                    if (row.type == type && row.domain == gc::ProductionDomain::space && row.admission == gc::ProductionAdmission::allowed) {
                        submit(gc::ProductionCommand{planet, type, gc::ProductionAction::buy, gc::ProductionDomain::space});
                        bought = true;
                        break;
                    }
                if (bought) break;
            }
            misses = bought ? 0 : misses + 1;
            for (int i = 0; i < 30; ++i) step();
        }
        return until([&] { return !queued(); }, 30000, "the walkthrough's fleet is built");
    }
    // The player's warships and squadrons on the map, the types a battle fleet is gathered from.
    [[nodiscard]] std::vector<std::string_view> warships() const {
        std::vector<std::string_view> group;
        for (const std::string_view type : {"Vengeance_Frigate", "Crusader_Gunship", "StarViper_Squadron", "Skipray_Squadron", "IG88_Team"})
            if (!holders(type).empty()) group.push_back(type);
        return group;
    }
    [[nodiscard]] bool besieged(std::string_view planet_name) const {
        const auto now = snapshot();
        const auto fleets = now->fleets();
        return std::any_of(fleets.begin(), fleets.end(), [&](const auto& fleet) {
            return fleet.owner == empire && !fleet.motion.transit && fleet.orbit == planets.at(std::string(planet_name));
        });
    }
    // Where the fleets meet: a planet of the player's whose orbit is free, as ships that arrive one by one under an Empire
    // fleet are lost one by one.
    [[nodiscard]] std::string_view rally() const {
        for (const std::string_view name : {"Ryloth", "Hypori", "Saleucami"}) if (!besieged(name)) return name;
        return "Ryloth";
    }
    // An Empire fleet over one of the player's planets stops its station and its ships from being built: the warships gather
    // and win the orbit back.
    bool win_back(std::string_view planet_name) {
        if (!besieged(planet_name)) return true;
        const auto group = warships();
        if (!gather(group, rally()) || !send(group.front(), planet_name)) return false;
        return until([&] { return !besieged(planet_name); }, 600, "the Empire is driven from " + std::string(planet_name));
    }
    // A corruption uses up the Saboteur, so each planet needs a new one: bought at Ryloth, then waited for.
    bool build_saboteur() {
        if (!afford(1500)) return false;
        submit(gc::ProductionCommand{planets.at("Ryloth"), types.at("Underworld_Saboteur_Team"), gc::ProductionAction::buy, gc::ProductionDomain::ground});
        return until([&] { return !holders("Underworld_Saboteur").empty(); }, 20000, "a Saboteur is built");
    }
    // Every holder of the player's objects of `type` goes to `to`: a fleet moves, a landed one launches in its own fleet.
    bool send(std::string_view type, std::string_view to_name) {
        const auto to = planets.at(std::string(to_name));
        // A fleet a mission sent away (WST-134) takes an order only once it has arrived.
        if (!until([&] {
                const auto at = holders(type);
                return std::none_of(at.begin(), at.end(), [](const auto& holder) { return holder.transit; });
            }, 20000, std::string(type) + " has arrived")) return false;
        // A hero company alone in its transport can fall in an auto-resolved raid (WAR-38). A player then waits for its return.
        if (holders(type).empty()) {
            const auto lost = game.completed_tick();
            if (!until([&] { return !holders(type).empty(); }, 40000, std::string(type) + " returns to the map")) return false;
            battles.push_back(std::string(type) + " was away at tick " + std::to_string(lost) + ", back at tick " + std::to_string(game.completed_tick()));
        }
        const auto start = holders(type);
        expect(!start.empty(), std::string(type) + " is on the map");
        if (start.empty()) return false;
        const auto now = snapshot();
        // Nothing lifts off under an enemy fleet, not even one passing by, so a landed one is ordered up until it goes.
        const auto lift_off = [&] {
            std::map<gc::PlanetId, std::vector<eawr::sim::EntityId>> launches;
            for (const auto& holder : holders(type)) {
                if (holder.fleet) continue;
                if (holder.planet == to) submit(gc::LaunchFromSurface{{holder.id}, 0, 0}); // up to orbit there
                else launches[holder.planet].push_back(holder.id);
            }
            const auto current = snapshot();
            for (const auto& [from, units] : launches)
                if (const auto path = view::destination_path(*current, player, from, to, input_planets(*current), true))
                    submit(gc::LaunchFleet{units, *path, std::nullopt, 0});
        };
        // A fleet's departure pays the route's bribe (WGM-84/85), so a player waits until the credits cover it. The bribe is
        // what the route costs when the order goes out: an orbit along it may change hands while the player waits.
        const auto move = [&](const eawr::sim::EntityId id) {
            for (int quotes = 0; quotes < 20; ++quotes) {
                const auto current = snapshot();
                const auto fleets = current->fleets();
                const auto fleet = std::find_if(fleets.begin(), fleets.end(), [&](const auto& row) { return row.id == id; });
                if (fleet == fleets.end() || fleet->motion.transit || fleet->orbit == to) return true;
                const auto path = view::destination_path(*current, player, fleet->orbit, to, input_planets(*current), true);
                expect(path.has_value(), std::string(type) + " has a route to " + std::string(to_name));
                if (!path) return false;
                const auto& production = current->production();
                const auto bribe = !current->movement() ? std::nullopt
                    : gc::quote_route_bribe(player, fleet->members, *path, *current->movement(), current->planets(), current->control(),
                        production ? &*production : nullptr);
                const double owed = bribe ? static_cast<double>(bribe->raw()) / static_cast<double>(eawr::sim::math::Fixed::scale) + 1.0 : 0.0;
                if (credits() >= owed) { submit(gc::MoveFleet{id, *path, std::nullopt, false, 0}); return true; }
                if (!afford(owed)) return false;
            }
            expect(false, std::string(type) + "'s route bribe settles");
            return false;
        };
        unpaid.clear();
        for (const auto& holder : start) {
            if (holder.planet == to) continue;
            const auto path = view::destination_path(*now, player, holder.planet, to, input_planets(*now), true);
            expect(path.has_value(), std::string(type) + " has a route to " + std::string(to_name));
            if (!path) return false;
            if (holder.fleet && !move(holder.id)) return false;
        }
        lift_off();
        int waited = 0;
        const auto count = std::count_if(start.begin(), start.end(), [](const auto&) { return true; });
        // A move the game refused for want of credits is given again, as a player gives it again once the credits are there:
        // a fleet's own move, or the move of a fleet that lifted off and stays in orbit when its travel is refused (WGM-07).
        int retries = 0;
        bool broke = false;
        const bool arrived = until([&] {
            if (++waited % 90 == 0) lift_off();
            if (!unpaid.empty())
                for (const auto& holder : holders(type))
                    if (holder.fleet && std::erase(unpaid, holder.id) > 0)
                        if (++retries > 10 || !move(holder.id)) broke = true;
            if (broke) return true;
            const auto at = holders(type);
            return !at.empty() && static_cast<std::ptrdiff_t>(at.size()) <= count
                && std::all_of(at.begin(), at.end(), [&](const auto& holder) { return holder.fleet && !holder.transit && holder.planet == to; });
        }, 20000, std::string(type) + " arrives at " + std::string(to_name));
        expect(!broke, std::string(type) + "'s refused move is given again once the credits cover it");
        return arrived && !broke;
    }
    // The Saboteur's corruption at the planet it orbits: the drop on the planet's own tile, the menu opened as the HUD reports
    // it, then the menu's order for the choice of `type`.
    bool corrupt(gc::corruption_fixture::Type type, std::string_view planet_name) {
        const auto planet = planets.at(std::string(planet_name));
        const auto where = place(saboteur);
        const auto& host = game.galaxy().setup().ability_host;
        if (!where || !host) return false;
        const auto now = snapshot();
        const auto tile = view::ability_drop_candidate(*now, player, where->dragged, *host, {}, planet);
        expect(tile.has_value(), "the Saboteur shows an action tile at " + std::string(planet_name));
        if (!tile) return false;
        submit(gc::PrepareGalacticAbility{tile->actor, planet, gc::AbilityKind::corruption});
        std::shared_ptr<const gc::GalacticSnapshot> held;
        const gc::CorruptionMenu* menu{};
        if (!until([&] { held = snapshot(); menu = held->corruption_menu(); return menu && menu->planet == planet && menu->player == player; },
                120, "the Corrupt Planet menu at " + std::string(planet_name))) return false;
        submit(gc::CorruptionDialogOpened{planet});
        if (before_choice) {
            if (!before_choice()) return false;
            held = snapshot(); menu = held->corruption_menu();
            if (!menu || menu->planet != planet) return false;
        }
        const gc::ObservedCorruptionChoice* chosen{};
        for (const auto& row : menu->choices) if (row.prepared.choice.type == type) chosen = &row;
        if (chosen && !chosen->affordable && chosen->live_prepared) {
            const double price = static_cast<double>(chosen->live_prepared->price.raw()) / static_cast<double>(1 << 24);
            if (!afford(price)) return false;
            held = snapshot(); menu = held->corruption_menu(); chosen = nullptr;
            if (menu) for (const auto& row : menu->choices) if (row.prepared.choice.type == type) chosen = &row;
        }
        const bool ready = chosen && chosen->live_prepared && chosen->affordable && chosen->units_satisfied && chosen->missions_satisfied
            && chosen->planets_satisfied;
        if (!ready && chosen)
            std::cerr << "  " << planet_name << ": affordable=" << chosen->affordable << " units=" << chosen->units_satisfied
                << " (" << chosen->available_units << ") missions=" << chosen->missions_satisfied << " planets=" << chosen->planets_satisfied << '\n';
        expect(ready, "the corruption choice can be executed at " + std::string(planet_name));
        if (!ready) return false;
        submit(gc::ExecutePreparedAbility{*chosen->live_prepared});
        return true;
    }
};

eawr::platform::CampaignServiceConfiguration install_story_runtime(cp::CampaignRoot& root, const Installed& installed, const cp::CampaignSetupPlan& plan,
    const cp::CampaignSetupServices& services, std::shared_ptr<const cp::StockSpaceEntry> space,
    eawr::platform::CampaignServiceConfiguration configuration = {});

// `tiny`: the space missions win by themselves (missions_overlay) and the walk goes on through Act I; otherwise the stock
// piracy mission runs for two minutes, or with `play` is played to its end, which must be a win that corrupts Mandalore.
// `bespin` (with `tiny`): after mission 7 the walk takes the optional Bespin piracy story mission and plays it to its end.
void story_walk(bool tiny, bool play = false, bool bespin = false) {
    const Overlay folder{std::filesystem::current_path() / ("story-walk-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    const Installed installed(tiny ? missions_overlay(folder) : base_mounts());
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    install_story_runtime(root, installed, plan, services, space);
    eawr::platform::ThreadWorkerAdapter executor(1);
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    Walk walk(*root.game(), human, installed.player_of(plan, "Underworld"), executor);
    walk.empire = installed.player_of(plan, "Empire");
    const auto names = tactical_type_names(installed);
    walk.type_names = &names;
    walk.files = installed.files.get();
    for (const auto& location : plan.locations()) if (location.planet) walk.planets.emplace(location.original_type, location.planet->id);
    for (const auto& binding : plan.type_bindings()) walk.types.emplace(binding.original_type, binding.id);
    walk.market_items = must(cp::load_black_market_item_names(*installed.files));
    // Every way out of the walk but the end it was asked to reach is a failure.
    const auto report = [&](const bool complete = false) {
        expect(complete, "the walk goes on to its end");
        for (const auto& line : walk.refused) std::cerr << "  refused: " << line << '\n';
        for (const auto& line : walk.battles) std::cerr << "  " << line << '\n';
    };
    using Type = gc::corruption_fixture::Type;
    // WST-134: the ships parked in the planet's orbit by owner, when a linked mission starts and right after it is won.
    const auto orbit = [&](std::string_view planet) {
        std::map<gc::PlayerId, std::size_t> ships;
        for (const auto& fleet : walk.snapshot()->fleets())
            if (fleet.orbit == walk.planets.at(std::string(planet)) && !fleet.motion.transit) ships[fleet.owner] += fleet.members.size();
        return ships;
    };
    // `earlier`: the orbit taken when the mission started, for a mission the walk has already played to its end.
    const auto linked_mission = [&](std::string_view planet, const bool player_leaves,
                                    const std::optional<std::map<gc::PlayerId, std::size_t>>& earlier = std::nullopt) {
        const auto before = earlier ? *earlier : orbit(planet);
        if (!earlier) {
            walk.result.reset();
            if (!walk.until([&] { return walk.result.has_value(); }, 3000, std::string(planet) + ": the mission ends")) return false;
        }
        const auto after = orbit(planet);
        const auto line = [&](const char* when, const auto& ships) {
            std::cerr << "  " << planet << ' ' << when << ':';
            for (const auto& [owner, count] : ships) std::cerr << " player " << owner << (owner == walk.player ? " (human) " : " ") << count;
            std::cerr << (ships.empty() ? " nobody\n" : "\n");
        };
        line("before the mission", before); line("after the mission", after);
        auto expected = before;
        std::erase_if(expected, [&](const auto& row) { return (row.first == walk.player) == player_leaves; });
        expect(walk.result->winner == walk.player && before.contains(walk.player) && after == expected, std::string(planet)
            + (player_leaves ? ": RETREAT_PLAYER sends the player's fleets away and leaves the others" : ": DESTROY_AI leaves only the player's fleets"));
        return true;
    };

    // Mission 1 (land, played as won), then the tutorial asks for a Saboteur.
    if (!walk.event("UNDERWORLD_CORRUPTION_TUTORIAL_TASK_TEXT_00")) return report();
    walk.submit(gc::ProductionCommand{walk.planets.at("Ryloth"), walk.types.at("Underworld_Saboteur_Team"), gc::ProductionAction::buy,
        gc::ProductionDomain::ground});
    if (!walk.event("BUILD_A_SABOTEUR_00") || !walk.event("UNDERWORLD_CORRUPTION_TUTORIAL_TASK_TEXT_01")) return report();
    // Honoghr: intimidation needs Urai Fen (anywhere: unit requirements pool the owner's units, WGCH-49); its land mission is
    // played as won.
    if (!walk.send("Underworld_Saboteur", "Honoghr_Story")) return report();
    if (!walk.corrupt(Type::intimidation, "Honoghr_Story")) return report();
    if (!walk.event("CORRUPT_HONOGHR_M01A") || !walk.event("CORRUPTION_TUT_PLAYER_CLOSES_MISSION_END_SCREEN")
        || !walk.event("UNDERWORLD_CORRUPTION_TUTORIAL_TASK_TEXT_20")) return report();
    expect(std::any_of(walk.battles.begin(), walk.battles.end(), [](const auto& line) { return line.ends_with("(Begin)"); })
        && !walk.game.pending_land_mission(),
        "WST-123: the Honoghr mission waited behind its banner and was played as won when Begin was pressed");
    // Shola: racketeering needs three Disruptor mercenaries, and uses them up.
    for (int i = 0; i < 3; ++i)
        walk.submit(gc::ProductionCommand{walk.planets.at("Ryloth"), walk.types.at("Underworld_Disruptor_Merc_Squad"),
            gc::ProductionAction::buy, gc::ProductionDomain::ground});
    if (!walk.until([&] { return walk.holders("Underworld_Disruptor_Merc").size() >= 3; }, 20000, "three Disruptor squads are built")
        || !walk.build_saboteur()) return report();
    if (!walk.send("Underworld_Saboteur", "Shola") || !walk.corrupt(Type::racketeering, "Shola")) return report();
    if (!walk.event("CORRUPT_SHOLA_FOR_TUT") || !walk.event("UNDERWORLD_CORRUPTION_TUTORIAL_TASK_TEXT_50")) return report();
    // Mandalore: piracy needs Tyber Zann, and is a space mission.
    if (!walk.build_saboteur() || !walk.send("Underworld_Saboteur", "Mandalore_Story")) return report();
    if (!walk.corrupt(Type::piracy, "Mandalore_Story")) return report();
    if (!walk.until([&] { return walk.game.battle() != nullptr; }, 3000, "the piracy mission battle starts")) return report();
    const auto seen = [&](std::string_view type) { return std::find(walk.presented.begin(), walk.presented.end(), type) != walk.presented.end(); };
    if (play) {
        const auto played = walk.until([&] { return walk.result.has_value(); }, 30 * 60 * 30, "the piracy mission ends");
        expect(played && walk.result->winner == walk.player, "the stock piracy mission is played to a win");
        expect(walk.problems.empty(), "the stock piracy mission raises no error");
        if (played) static_cast<void>(walk.event("CORRUPT_MANDALORE_FOR_TUT"));
        std::cerr << "  piracy mission: " << walk.orders << " orders, " << walk.battle_ticks << " battle ticks\n";
        for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
        for (const auto& line : walk.problems) std::cerr << "  piracy mission: " << line << '\n';
        return report(true);
    }
    if (!tiny) {
        if (const auto* battle = walk.game.battle()) {
            // WGT-125: the mission's own fighters and bombers are placed on its map; each squadron comes with its craft.
            const auto players = battle->players();
            std::size_t flights = 0;
            for (const auto& squadron : battle->squadrons())
                if (const auto container = battle->unit_state(squadron.container); container && !squadron.members.empty()
                    && std::any_of(players.begin(), players.end(), [&](const auto& row) { return row.player_id == container->owner && row.commandable(); })
                    && container->owner != 0 && walk.type_name(container->type_id).find("Squadron") != std::string::npos)
                    ++flights;
            expect(flights >= 14, "WGT-125: the piracy mission's placed squadrons start with their craft");
            // WGT-126: and they count toward the player's population, as in the original (14 of 25 at the start).
            std::uint32_t population = 0;
            if (const auto view = battle->snapshot())
                for (const auto& row : view->economy()) if (row.player == walk.player) population = row.population;
            expect(population == 14, "WGT-126: the placed squadrons count 14 population (" + std::to_string(population) + ")");
        }
        // FL-13: the station's map record stores its garrison flag off, so it launches no garrison. BHR-01: its map hint names
        // the live station, so the script's lure reads its real hull: below 90 % the Pirates' StarViper squadrons come in.
        bool garrison = false;
        std::optional<std::uint64_t> lured, reinforced;
        const auto named = [&](const tt::UnitState& unit, std::string_view name) {
            const auto type = walk.type_name(unit.type_id);
            return std::equal(type.begin(), type.end(), name.begin(), name.end(),
                [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
        };
        walk.on_tick = [&] {
            const auto* session = walk.game.battle();
            if (!session) return;
            std::optional<tt::PlayerId> pirates;
            for (const auto& unit : session->units()) {
                garrison = garrison || named(unit, "Pirate_Fighter") || named(unit, "IPV1_System_Patrol_Craft") || named(unit, "Pirate_Frigate");
                if (!named(unit, "Pirate_Asteroid_Non_Victory")) continue;
                pirates = unit.owner;
                const auto state = session->durability_state(unit.entity_id);
                const auto* profile = session->durability().find(unit.type_id);
                if (!lured && state && profile && Walk::metres(state->hull) < 0.9 * Walk::metres(profile->max_hull)) lured = session->completed_tick();
            }
            if (pirates && !reinforced)
                for (const auto& unit : session->units())
                    if (unit.owner == *pirates && named(unit, "StarViper_Fighter")) { reinforced = session->completed_tick(); break; }
        };
        walk.until([&] { return walk.battle_ticks > 3600 || walk.game.battle() == nullptr; }, 5000, "two minutes of the piracy mission");
        walk.on_tick = nullptr;
        expect(!garrison, "FL-13: the piracy mission's station launches no garrison (its map record stores the flag off)");
        if (lured && walk.game.battle() && *lured + 600 <= walk.game.battle()->completed_tick())
            expect(reinforced.has_value(), "BHR-01: the station's hint names it, so its lure brings the Pirates' StarVipers");
        // WGT-124: the Pirates run the AI player the story campaign gives them (`None`), whose freestore finds its targets.
        expect(walk.problems.empty(), "WGT-124: two minutes of the piracy mission raise no script error");
        for (const auto& line : walk.problems) std::cerr << "  piracy mission: " << line << '\n';
        expect(walk.game.battle() != nullptr && walk.game.battle()->story_world().victory_waits == 0,
            "the stock piracy mission runs with its plot and leaves ordinary victory to the battle");
        expect(seen("ADD_OBJECTIVE"), "the piracy mission's objectives appear");
        return report(true);
    }
    if (!walk.until([&] { return walk.result.has_value(); }, 3000, "the piracy mission ends")) return report();
    expect(walk.result->winner == walk.player, "the piracy mission is won");
    if (!walk.event("CORRUPT_MANDALORE_FOR_TUT") || !walk.event("UNDERWORLD_REVEAL_YAVIN", 40000)) return report();
    // Yavin: the Tyber's fleet enters and the mission's LINK_TACTICAL starts the story battle.
    if (!walk.send("Tyber_Zann_Passenger", "Yavin")) {
        if (!walk.game.battle()) return report();
    }
    if (!walk.until([&] { return walk.reached("UNDERWORLD_ACTI_M02_START") && walk.game.battle() != nullptr; }, 3000,
            "the Yavin mission's battle starts") || !linked_mission("Yavin", true)) return report();
    if (!walk.event("UNDERWORLD_MISSION_TWO_COMPLETED", 3000) || !walk.event("UP_M02_END_SCREEN", 600)) return report();
    // The black market tutorial: Kuat corrupted with the black market, then Tyber Zann alone at Kuat buys the Disruptor tech.
    if (!walk.event("UNDERWORLD_BLACK_MARKET_TUTORIAL_TASK_TEXT_00", 40000) || !walk.build_saboteur()
        || !walk.send("Underworld_Saboteur", "Kuat") || !walk.corrupt(Type::black_market, "Kuat")
        || !walk.event("CORRUPT_KUAT_FOR_BM_TUT") || !walk.event("UNDERWORLD_BLACK_MARKET_TUTORIAL_TASK_TEXT_01")) return report();
    // Tyber's arrival event is perpetual (it re-arms when it fires), so the walk waits on the purchase instead.
    if (!walk.send("Tyber_Zann_Passenger", "Kuat") || !walk.buy("Kuat", "Disruptor_Tech") || !walk.event("TYBER_ENTERS_BLACK_MARKET", 600)
        || !walk.event("BUY_DISRUPTOR_TECH", 600)) return report();
    if (!walk.event("UNDERWORLD_TASK_MESSAGE_SALEUCAMI_CORRUPT", 40000) || !walk.build_saboteur()
        || !walk.send("Underworld_Saboteur", "Saleucami") || !walk.corrupt(Type::intimidation, "Saleucami")
        || !walk.event("CORRUPT_SALEUCAMI_INTIMIDATION")) return report();
    if (!walk.event("UNDERWORLD_SABOTAGE_TUTORIAL_ACTI_TASK_TEXT_01", 40000) || !walk.build_saboteur()
        || !walk.send("Underworld_Saboteur", "Saleucami") || !walk.sabotage("Saleucami", "Hutt_Ground_Base_Shield")
        || !walk.event("UNDERWORLD_SABOTAGE_TUTORIAL_ACTI_TASK_COMPLETED", 3000)) return report();
    // Mission 3: Urai Fen lands on Saleucami; the landing starts the mission (WST-118), played as won (WST-116).
    if (!walk.event("FLASH_SALEUCAMI_FOR_MISSION_03", 40000) || !walk.send("Urai_Fen", "Saleucami")) return report();
    if (const auto urai = walk.holders("Urai_Fen"); !urai.empty()) walk.submit(gc::LandFleet{urai.front().id, walk.planets.at("Saleucami")});
    if (!walk.event("UNDERWORLD_ACTI_M03_START", 600) || !walk.event("UNDERWORLD_MISSION_03_COMPLETED", 600)
        || !walk.event("GIVE_SALEUCAMI_TO_UNDERWORLD", 600)) return report();
    // Mission 4: Tyber Zann lands on Hypori.
    if (!walk.event("UNDERWORLD_REVEAL_HYPORI", 40000) || !walk.send("Tyber_Zann_Passenger", "Hypori")) return report();
    if (const auto tyber = walk.holders("Tyber_Zann_Passenger"); !tyber.empty()) walk.submit(gc::LandFleet{tyber.front().id, walk.planets.at("Hypori")});
    if (!walk.event("UNDERWORLD_ACTI_M04_START", 600) || !walk.event("UNDERWORLD_MISSION_FOUR_COMPLETED", 600)
        || !walk.event("GIVE_HYPORI_TO_UNDERWORLD", 600)) return report();

    // Act II. The sabotage tutorial: a Saboteur alone reaches Dathomir; sabotage needs a corrupted planet (WGCH-77), so it
    // corrupts Dathomir (racketeering), and a second one sabotages the long-range scanner.
    if (!walk.event("UNDERWORLD_SABOTAGE_TUTORIAL_TASK_TEXT_00", 60000) || !walk.build_saboteur()
        || !walk.send("Underworld_Saboteur", "Dathomir") || !walk.event("SABOTEUR_GETS_TO_DATHOMIR", 600)
        || !walk.corrupt(Type::racketeering, "Dathomir")
        || !walk.until([&] { return walk.corruption("Dathomir") != Type::none; }, 3000, "Dathomir is corrupted")
        || !walk.build_saboteur() || !walk.send("Underworld_Saboteur", "Dathomir")
        || !walk.sabotage("Dathomir", "Empire_Orbital_Long_Range_Scanner")
        || !walk.event("UNDERWORLD_SABOTAGE_TUTORIAL_TASK_COMPLETED", 3000)) return report();
    // Mission 6: Tyber Zann and Urai Fen, alone in one fleet, enter Dathomir.
    if (!walk.event("A02M06_STORY_DIALOG_BEGIN", 60000)) return report();
    // Winning it brings Thrawn's threat and two Empire fleets, for Ryloth and Saleucami, and more follow: before Tyber Zann
    // goes, every station is up and a fleet guards Ryloth. The second round finishes a station that an Empire raid cut off.
    for (int round = 0; round < 2; ++round)
        if (!walk.upgrade_stations() || !walk.build_fleet({"Crusader_Gunship", "StarViper_Squadron", "Skipray_Squadron"})
            || !walk.win_back("Saleucami") || !walk.win_back("Hypori")) return report();
    if (!walk.gather(walk.warships(), "Ryloth")) return report();
    if (const auto tyber = walk.holders("Tyber_Zann_Passenger"); tyber.empty()
        || !walk.gather({"Tyber_Zann_Passenger", "Urai_Fen"}, walk.planet_name(tyber.front().planet))) return report();
    if (!walk.send("Tyber_Zann_Passenger", "Dathomir")) return report();
    if (!walk.event("UNDERWORLD_ACTII_M06_START", 600)
        || !walk.event("UNDERWORLD_MISSION_SIX_COMPLETED", 600)) return report();
    // Mission 7: the plot disables the player's invasion of Bespin (WST-42). With Tyber Zann and Urai Fen there, still in one
    // fleet since mission 6, its script sends the mission start and INVADE_PLANET lands Tyber (WST-43).
    if (!walk.event("UNDERWORLD_MISSION_07_REVEAL_BESPIN", 60000) || !walk.send("Tyber_Zann_Passenger", "Bespin_Story")) return report();
    const auto refusals = [&] {
        return std::count_if(walk.refused.begin(), walk.refused.end(), [](const auto& line) {
            return line.starts_with("order at tick") && line.find("movement_blocked") != std::string::npos;
        });
    };
    const auto before = refusals();
    if (const auto tyber = walk.holders("Tyber_Zann_Passenger"); !tyber.empty()) walk.submit(gc::LandFleet{tyber.front().id, walk.planets.at("Bespin_Story")});
    for (int i = 0; i < 3; ++i) walk.step();
    expect(refusals() == before + 1, "WST-42: the player's own landing at Bespin is refused");
    if (!walk.event("UNDERWORLD_ACTII_M07_START", 3000) || !walk.event("UNDERWORLD_MISSION_07_COMPLETED", 600)) return report();
    if (bespin) {
        // Winning mission 7 lifts Bespin's corruption lock; piracy there needs Tyber Zann and starts the story space mission
        // on Bespin's piracy story map.
        if (!walk.event("UNLOCK_CORRUPTION_BESPIN", 600) || !walk.build_saboteur() || !walk.send("Underworld_Saboteur", "Bespin_Story")
            || !walk.corrupt(Type::piracy, "Bespin_Story")) return report();
        walk.result.reset();
        walk.problems.clear();
        walk.battle_log.clear();
        const auto orders = walk.orders;
        const auto ticks = walk.battle_ticks;
        if (!walk.until([&] { return walk.game.battle() != nullptr; }, 3000, "the Bespin piracy mission battle starts")) return report();
        const auto played = walk.until([&] { return walk.result.has_value(); }, 30 * 60 * 30, "the Bespin piracy mission ends");
        expect(played && walk.result->winner == walk.player, "the Bespin piracy story mission is played to a win");
        expect(walk.problems.empty(), "the Bespin piracy story mission raises no error");
        std::cerr << "  Bespin piracy mission: " << walk.orders - orders << " orders, " << walk.battle_ticks - ticks << " battle ticks\n";
        for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
        for (const auto& line : walk.problems) std::cerr << "  Bespin piracy mission: " << line << '\n';
        if (played) walk.until([&] { return walk.corruption("Bespin_Story") == Type::piracy; }, 3000, "Bespin is corrupted with piracy");
        return report(true);
    }
    // Mission 9 (space), played as the walkthrough plays it: the orbits the Empire took won back, every station up, Vengeances
    // and Crusaders to the population cap, all of them with Tyber Zann, the StarVipers, Skiprays and IG-88 in one fleet; in the
    // battle the walkthrough's tactics. It must be won: destroying every Empire unit after Thrawn leaves.
    if (!walk.event("UNDERWORLD_MISSION_09_REVEAL_CARIDA", 60000) || !walk.build_fleet() || !walk.win_back("Ryloth")
        || !walk.win_back("Saleucami") || !walk.win_back("Hypori") || !walk.upgrade_stations() || !walk.build_fleet()) return report();
    std::vector<std::string_view> group{"Tyber_Zann_Passenger"};
    for (const auto type : walk.warships()) group.push_back(type);
    if (!walk.gather(group, walk.rally()) || !walk.send("Tyber_Zann_Passenger", "Carida")) return report();
    if (!walk.until([&] { return walk.reached("UNDERWORLD_ACTII_M09_START") && walk.game.battle() != nullptr; }, 3000,
            "the Carida mission's battle starts")) return report();
    const auto carida_before = orbit("Carida");
    walk.result.reset();
    walk.walkthrough = true;
    walk.shield_rest = true;
    walk.guards.emplace_back("CRUSADER_GUNSHIP", "THE_PEACEBRINGER");
    const auto carida = walk.battle_ticks;
    const bool fought = walk.until([&] { return walk.result.has_value(); }, 30 * 60 * 30, "the Carida mission ends");
    walk.walkthrough = false;
    walk.shield_rest = false;
    walk.guards.pop_back();
    std::cerr << "  Carida mission: " << walk.battle_ticks - carida << " battle ticks\n";
    expect(fought && walk.result->winner == walk.player, "the Carida mission, with the walkthrough's fleet and tactics, is won");
    if (!fought || walk.result->winner != walk.player || !linked_mission("Carida", true, carida_before)
        || !walk.event("UNDERWORLD_MISSION_09_COMPLETED", 3000)) return report();
    // The old Tyber Zann is removed (REMOVE_UNIT, WST-119) and Tyber with the Peacebringer takes his place.
    if (!walk.event("SPAWN_NEW_TYBER_WITH_PEACEBRINGER", 3000)) return report();
    expect(walk.holders("Tyber_Zann_Passenger").empty() && !walk.holders("Tyber_Zann").empty(),
        "WST-40/119: the old Tyber Zann is removed with his transport; the new one is on the map");

    // Act III. Mission 11: Tyber Zann, Urai Fen and Silri, alone in one fleet, enter Coruscant.
    if (!walk.event("UNDERWORLD_A03M11_INTRO_DIALOG_08B", 80000)) return report();
    if (const auto tyber = walk.holders("Tyber_Zann"); tyber.empty()
        || !walk.gather({"Tyber_Zann", "Urai_Fen", "Silri"}, walk.rally())) return report();
    if (!walk.send("Tyber_Zann", "Coruscant") || !walk.event("UNDERWORLD_ACTII_M11_START", 600)
        || !walk.event("UNDERWORLD_MISSION_11_COMPLETED", 600)) return report();
    // Mission 12 (space): Tyber Zann enters Kuat; winning it wins the campaign.
    if (!walk.event("STORY_DIALOG_ACTIII_MISSION_12", 80000) || !walk.send("Tyber_Zann", "Kuat")) return report();
    if (!walk.until([&] { return walk.reached("UNDERWORLD_ACTII_M12_START") && walk.game.battle() != nullptr; }, 3000,
            "the Kuat mission's battle starts")) return report();
    expect(walk.snapshot()->victory() && walk.snapshot()->victory()->waits == 2 && !walk.snapshot()->victory()->pending,
        "WGS-178: the campaign's two holds keep ordinary victory back until mission 12 is won");
    if (!linked_mission("Kuat", false) || !walk.event("UNDERWORLD_MISSION_12_COMPLETED", 3000) || !walk.event("UNDERWORLD_WINS_THE_GAME", 600))
        return report();
    walk.until([&] { return walk.snapshot()->victory()->result_dispatched; }, 300, "the campaign ends");
    const auto& ending = walk.snapshot()->victory()->pending;
    expect(ending && ending->kind == gc::VictoryKind::story_forced && ending->player == walk.player,
        "WST-45: winning mission 12 ends the campaign for the Underworld");
    report(true);
}

// A stock space mission played for two minutes with its own plot and script: Tyber Zann's company starts at the mission's
// planet (the overlay) and goes up into orbit, and the campaign's main plot is replaced by the mission's LINK_TACTICAL with
// the parameters the installed plot gives its start event.
// `story_types`: types the mission's battle must be able to create although no roster or map brings them: one only the
// mission's own script names, and one no script names at all, as a name a script builds at run time (WST-45).
struct MissionCase {
    std::string_view label, start_event, planet, team; std::vector<std::string_view> escort{}; std::vector<std::string_view> story_types{};
    std::optional<std::uint32_t> population{}; // the player's population on the battle HUD at the start, where the original's is known
    // Where a played walk must get to when it does not win yet: the stage's name and the plot lines that mark it (MIS-C5).
    std::string_view stage_name{}; std::vector<std::string_view> stage{};
    // Where the retail capture of the mission hands the controls back after its intro (battle ticks), when one was taken.
    std::uint64_t hand_back_from{}, hand_back_to{};
    // Once a unit of this type has entered, the mission's enemy loses everything the story counts (WST-39), and the battle must
    // be won. `after`: the stock campaign events that must then trigger.
    std::string_view cleared_after{}; std::vector<std::string_view> after{};
    bool hold_errand{}; // see Walk::hold_errand
    std::string_view rally_objective{}, rally_ship{}; // see Walk::rally_objective
    bool skip_intro{}; // see Walk::skip_intro
};
// `play`: played to its end, which must be a win (or, with a stage, to that stage); otherwise two minutes, which must raise
// no error.
void stock_mission(const MissionCase& mission, const int minutes, const bool play) {
    const Overlay folder{std::filesystem::current_path() / ("stock-mission-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    std::filesystem::create_directories(folder.directory / "xml");
    {
        const auto plain = std::make_shared<const eawr::vfs::Vfs>(must(eawr::vfs::Vfs::mount(base_mounts())));
        auto campaigns = read_text(*plain, "data/xml/campaigns_underworld_story.xml");
        const std::string ryloth = "Underworld, Ryloth, Tyber_Zann_Team_No_Peacebringer";
        const auto at = campaigns.find(ryloth);
        if (at == std::string::npos) throw std::runtime_error("Tyber's starting force is not where the test expects it");
        // The fleet a player builds and brings along: one starting force line each, at the mission's planet.
        std::string forces = "Underworld, " + std::string(mission.planet) + ", " + std::string(mission.team);
        for (const auto ship : mission.escort)
            forces += " </Starting_Forces>\n\t\t<Starting_Forces> Underworld, " + std::string(mission.planet) + ", " + std::string(ship);
        campaigns.replace(at, ryloth.size(), forces);
        write_text(folder.directory / "xml" / "campaigns_underworld_story.xml", campaigns);
        const auto stock = read_text(*plain, "data/xml/story_campaign_underworld.xml");
        const auto begin = stock.find("<Event Name=\"" + std::string(mission.start_event) + "\">");
        const auto end = begin == std::string::npos ? begin : stock.find("</Event>", begin);
        if (end == std::string::npos) throw std::runtime_error(std::string(mission.label) + ": the start event is not in the installed plot");
        const auto body = stock.substr(begin, end - begin);
        std::vector<std::string> params;
        for (int slot = 1; slot <= 14; ++slot) {
            const auto open = "<Reward_Param" + std::to_string(slot) + ">";
            const auto from = body.find(open);
            std::string value;
            if (from != std::string::npos) value = body.substr(from + open.size(), body.find('<', from + open.size()) - from - open.size());
            params.push_back(value);
        }
        std::string follow;
        for (const auto name : mission.after) {
            const auto from = stock.find("<Event Name=\"" + std::string(name) + "\">");
            const auto to = from == std::string::npos ? from : stock.find("</Event>", from);
            if (to == std::string::npos) throw std::runtime_error(std::string(mission.label) + ": " + std::string(name) + " is not in the installed plot");
            follow += "\t" + stock.substr(from, to - from) + "</Event>\n";
        }
        write_text(folder.directory / "xml" / "story_campaign_underworld.xml", "<?xml version=\"1.0\" ?>\n<Story>\n"
            + event("Test_Start_Mission", "STORY_ELAPSED", {"1"}, "LINK_TACTICAL", params) + follow + "</Story>\n");
    }
    auto layered = base_mounts();
    layered.insert(layered.begin(), {"stock-mission-overlay", folder.directory, "data", {}});
    const Installed installed(layered);
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    auto* game = root.game();
    const auto underworld = installed.player_of(plan, "Underworld");
    eawr::platform::ThreadWorkerAdapter executor(1);
    gc::TypeId team{};
    for (const auto& binding : plan.type_bindings()) if (binding.original_type == mission.team) team = binding.id;
    eawr::sim::EntityId tyber{};
    for (const auto& object : game->galaxy().snapshot()->actor_records())
        if (!object.dead && object.owner == underworld && object.original_type == team) tyber = object.id;
    if (!tyber) throw std::runtime_error(std::string(mission.label) + ": Tyber's company is not at the mission planet");
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    const auto names = tactical_type_names(installed);
    Walk walk(*game, human, underworld, executor);
    walk.type_names = &names;
    walk.hold_errand = mission.hold_errand;
    walk.rally_objective = mission.rally_objective; walk.rally_ship = mission.rally_ship;
    walk.skip_intro = mission.skip_intro;
    walk.files = installed.files.get();
    walk.submit(gc::LaunchFromSurface{{tyber}, 0, 0});
    const std::string label(mission.label);
    walk.until([&] { return walk.game.battle() != nullptr; }, 3000, label + ": the mission's battle starts");
    if (const auto* battle = walk.game.battle())
        expect(!tt::story_force_gone(battle->victory(), battle->units(), underworld),
            label + ": the player's fleet counts from the first story service (WST-39)");
    if (mission.population) if (const auto* battle = walk.game.battle()) {
        std::uint32_t population = 0;
        if (const auto view = battle->snapshot())
            for (const auto& row : view->economy()) if (row.player == underworld) population = row.population;
        expect(population == *mission.population, label + ": the player's population starts at "
            + std::to_string(*mission.population) + " (" + std::to_string(population) + ")");
    }
    std::uint64_t slot = 0xFFFFF;
    for (const auto name : mission.story_types) if (const auto* conflict = walk.game.conflict(); conflict && walk.game.battle()) {
        // WST-45: created the way a mission script creates a unit, the type stands in the battle.
        const auto type = eawr::battle::type_id(std::string(name));
        walk.order(*conflict, underworld, {}, tt::ScriptCreateObjectPayload{type, underworld, {},
            tt::script_creation_namespace | (slot-- << tt::script_reference_member_bits), 0});
        const auto standing = [&] {
            const auto* battle = walk.game.battle();
            if (!battle) return false;
            const auto units = battle->units();
            return std::any_of(units.begin(), units.end(), [&](const auto& unit) { return unit.type_id == type && unit.owner == underworld; });
        };
        expect(walk.until(standing, 300, label + ": " + std::string(name) + " is created"),
            label + ": " + std::string(name) + " is created in the mission's battle");
    }
    if (!mission.story_types.empty()) if (const auto recording = walk.game.battle_record()) {
        // WST-45: the battle's replay loads alone with the same tables, story lookups included.
        const auto restored = cp::load_standalone_space_replay(*recording, *installed.files, installed.loaded.catalog);
        expect(restored.has_value(), label + ": the story battle's replay loads alone with the same tables"
            + (restored ? std::string{} : " (" + restored.error().message + ")"));
    }
    if (const auto* conflict = walk.game.conflict(); conflict && walk.game.battle() && !mission.story_types.empty()) {
        // MIS-C11: what the check created leaves again before the player gets control; a player has none of it.
        std::vector<eawr::sim::EntityId> created;
        for (const auto& unit : walk.game.battle()->units())
            for (const auto name : mission.story_types)
                if (unit.owner == underworld && unit.type_id == eawr::battle::type_id(std::string(name))) created.push_back(unit.entity_id);
        walk.order(*conflict, underworld, created, tt::ScriptDespawnPayload{});
        const auto gone = [&] {
            const auto* battle = walk.game.battle();
            return battle && std::none_of(created.begin(), created.end(), [&](const auto id) { return static_cast<bool>(battle->unit_state(id)); });
        };
        expect(walk.until(gone, 60, label + ": the created types leave"), label + ": the types the check created leave the battle again");
    }
    const auto hand_back = [&] {
        if (mission.hand_back_to == 0) return;
        expect(walk.controls_released && *walk.controls_released >= mission.hand_back_from && *walk.controls_released <= mission.hand_back_to,
            label + ": WST-121: the intro's speech plays at its own length, so the controls come back when retail's do (tick "
                + (walk.controls_released ? std::to_string(*walk.controls_released) : std::string("none")) + ")");
    };
    if (!play) {
        walk.until([&] { return walk.result.has_value() || walk.battle_ticks > 3600; }, 5000, label + ": two minutes of the mission");
        hand_back();
        expect(std::find(walk.presented.begin(), walk.presented.end(), "ADD_OBJECTIVE") != walk.presented.end(),
            label + ": the mission's objectives appear");
        expect(walk.problems.empty(), label + ": two minutes of the mission raise no error");
        for (const auto& line : walk.problems) std::cerr << "  " << label << ": " << line << '\n';
        return;
    }
    const auto enemy = installed.player_of(plan, "Empire");
    const auto trigger = mission.cleared_after.empty() ? tt::TypeId{} : eawr::battle::type_id(std::string(mission.cleared_after));
    bool clearing = false;
    if (trigger) walk.on_tick = [&] {
        const auto* battle = walk.game.battle();
        const auto* conflict = walk.game.conflict();
        if (!battle || !conflict || battle->completed_tick() % 30 != 0) return;
        const auto units = battle->units();
        if (!clearing && std::any_of(units.begin(), units.end(), [&](const auto& unit) { return unit.type_id == trigger; })) {
            clearing = true;
            std::cerr << "  " << label << ": the enemy is cleared from tick " << battle->completed_tick() << '\n';
        }
        if (!clearing) return;
        std::vector<eawr::sim::EntityId> doomed;
        const auto& counted = battle->victory().story_counted_types;
        for (const auto& unit : units)
            if (unit.owner == enemy && std::binary_search(counted.begin(), counted.end(), unit.type_id)) doomed.push_back(unit.entity_id);
        for (const auto id : doomed) walk.order(*conflict, underworld, {id}, tt::DamagePayload{eawr::sim::math::Fixed::from_raw(10000000LL * eawr::sim::math::Fixed::scale)});
    };
    const auto reached = [&] {
        return !mission.stage.empty() && std::all_of(mission.stage.begin(), mission.stage.end(), [&](const std::string_view line) {
            return std::any_of(walk.battle_log.begin(), walk.battle_log.end(),
                [&](const std::string& logged) { return logged.ends_with("plot " + std::string(line)); });
        });
    };
    if (!walk.until([&] { return walk.result.has_value() || reached(); }, minutes * 60 * 30,
            label + (mission.stage.empty() ? ": the mission ends" : ": the mission reaches " + std::string(mission.stage_name))))
        if (const auto* battle = walk.game.battle()) { // what is still on the field when the mission does not end
            std::map<std::string, int> left;
            for (const auto& unit : battle->units())
                if (unit.owner != 0) ++left["player " + std::to_string(unit.owner) + " " + walk.type_name(unit.type_id)];
            for (const auto& [what, count] : left) std::cerr << "  still there: " << count << " x " << what << '\n';
        }
    expect(std::find(walk.presented.begin(), walk.presented.end(), "ADD_OBJECTIVE") != walk.presented.end(),
        label + ": the mission's objectives appear");
    hand_back();
    if (mission.stage.empty()) expect(walk.result && walk.result->winner == underworld, label + ": the mission is won");
    else expect(reached(), label + ": the mission reaches " + std::string(mission.stage_name));
    expect(walk.problems.empty(), label + ": the mission raises no error");
    if (!mission.after.empty() && walk.result) {
        for (int i = 0; i < 300; ++i) walk.step();
        for (const auto name : mission.after)
            expect(walk.game.story_engine() && walk.game.story_engine()->triggered(plot_name, std::string(name)),
                label + ": the campaign's " + std::string(name) + " follows the win");
        for (const auto& line : walk.refused) std::cerr << "  " << label << ": " << line << '\n';
    }
    std::cerr << "  " << label << ": " << walk.orders << " orders, " << walk.battle_ticks << " battle ticks\n";
    for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
    for (const auto& line : walk.problems) std::cerr << "  " << label << ": " << line << '\n';
}

// The live session hosts the campaign's galactic story Lua, story-only when no seat acquires an AI controller (WST-03/53); a
// bare campaign root hosts none, so a walk whose plot needs its Lua installs the same runtime. The answer also restores a save.
eawr::platform::CampaignServiceConfiguration install_story_runtime(cp::CampaignRoot& root, const Installed& installed, const cp::CampaignSetupPlan& plan,
    const cp::CampaignSetupServices& services, std::shared_ptr<const cp::StockSpaceEntry> space,
    eawr::platform::CampaignServiceConfiguration configuration) {
    const auto* fog = installed.data.constant("AIUsesFogOfWarGalactic");
    if (!fog) throw std::runtime_error("the stock galactic AI fog policy is missing");
    const auto setup = must(cp::prepare_stock_galactic_ai_runtime(*installed.files, installed.loaded.catalog, installed.data, installed.types,
        plan, {}, std::make_shared<eawr::sim::InlineExecutor>(), eawr::data::retail::boolean(fog->text).value(), gc::galactic_max_objects,
        gc::galactic_max_objects, "Normal_Default", eawr::script::foc::galactic_ai::retail_service_periods,
        eawr::script::foc::galactic_ai::standard_async_schedule, nullptr, !cp::galactic_ai_selects_any_player(installed.data, plan)));
    const auto usability = must(cp::prepare_stock_galactic_ai_usability(installed.data, plan, setup->perception));
    cp::GalacticAiStockQueryFactory queries = [usability] {
        auto provider = std::make_shared<cp::GalacticAiUsabilityProvider>(usability);
        cp::GalacticAiStockQueries out;
        out.usability = [provider](auto who, const auto& snapshot, auto planet) { return provider->usability(who, snapshot, planet); };
        out.connectivity_publication = [provider](const auto& parent, auto& world, auto& engine, const auto& pool) {
            return provider->connectivity_publication(parent, world, engine, pool); };
        out.movement = [provider](auto who, const auto& snapshot, const auto& world, const auto& engine, const auto& pool) {
            return provider->movement(who, snapshot, world, engine, pool); };
        out.external.emplace("GALACTIC_USABILITY", std::move(provider));
        return eawr::core::Result<cp::GalacticAiStockQueries>::success(std::move(out));
    };
    must(cp::configure_galactic_ai_runtime(configuration, setup,
        must(cp::stock_galactic_ai_providers(setup, services.stock_starting_forces, std::move(space), std::move(queries)))));
    must(configuration.configure_native_ai(*root.game()));
    return configuration;
}

// #13380 (WGA-80): a campaign whose players are all human. The overlay's campaign assigns the Underworld an AI player type and the
// others none; the Underworld's fleet at Ryloth attacks another human at Shola, and the battle's question to the galaxy gets a number
// for the Underworld and none for the others. Nothing decides for the Underworld: up to the battle the galaxy, its journal and the
// scripts' state (their random streams among it) are those of the same campaign without an assigned type.
void human_perception() {
    const Overlay folder{std::filesystem::current_path() / ("human-perception-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    auto mounts = sandbox_overlay(folder);
    std::filesystem::create_directories(folder.directory / "xml" / "ai" / "perceptualequations");
    write_text(folder.directory / "xml" / "ai" / "perceptualequations" / "human_perception_test.xml",
        "<?xml version=\"1.0\" ?>\n<Equations>\n\t<Human_Test_Planets>Variable_Self.PlanetsControlledUnnormalized</Human_Test_Planets>\n"
        "\t<Human_Test_Target>Variable_Target.IsHumanControlled</Human_Test_Target>\n</Equations>\n");
    Installed installed(mounts);
    std::vector<std::string> playable;
    for (const auto& faction : installed.data.factions) if (faction.is_playable.value_or(false)) playable.push_back(faction.name);
    expect(playable.size() >= 2, "the campaign seats at least two humans");
    for (auto& seat : installed.options.seats) {
        const auto& faction = installed.options.players.at(seat.player - 1).faction;
        if (std::find(playable.begin(), playable.end(), faction) == playable.end()) continue;
        seat.kind = gc::SeatKind::human; seat.human_side_id = seat.player;
    }
    // With several humans there is no solo observer. Multiplayer needs two human fleets for a tactical
    // battle. Give the Empire the orbital defenders, leaving the planet itself in non-human hands.
    installed.options.solo_reference_human.reset();
    installed.options.mode = cp::CampaignSetupMode::multiplayer;
    const auto scenario = std::find_if(installed.data.campaigns.begin(), installed.data.campaigns.end(),
        [&](const auto& row) { return row.name == installed.campaign; });
    if (scenario == installed.data.campaigns.end()) throw std::runtime_error("missing sandbox campaign");
    for (auto& force : scenario->starting_forces) if (force.location == "Shola") {
        const auto* unit = installed.types.find(force.type);
        if (unit && std::any_of(unit->behavior.begin(), unit->behavior.end(), [](const auto& role) {
                return role == "DUMMY_STARSHIP" || role == "DUMMY_SPACE_FIGHTER_SQUADRON";
            })) force.faction = "Empire";
    }
    const auto type = [&] {
        for (const auto& faction : installed.data.factions) if (faction.name == "Underworld") return faction.basic_ai;
        return std::string();
    }();
    expect(!type.empty(), "the Underworld names an AI player type");

    struct Watched { std::vector<std::string> states; eawr::sim::galactic::GalacticReplay journal; std::size_t instances{}; };
    struct Answers { std::vector<eawr::script::foc::GalacticContextAnswer> rows; std::string galaxy; std::uint64_t tick{}; };
    // The campaign's control rows contribute to its content identity. Plan the same galaxy for both
    // runs, then vary only the assignment read by the live services.
    scenario->ai_player_control.clear();
    const auto plan = installed.plan();
    const auto campaign = [&](const bool assigned) {
        Watched watched;
        scenario->ai_player_control.clear();
        if (assigned) scenario->ai_player_control.push_back({"Underworld", type});
        expect(!cp::galactic_ai_selects_any_player(installed.data, plan), "#13380: no computer player in the campaign");
        expect(must(cp::campaign_serves_human_perception(*installed.files, installed.loaded.catalog, installed.data, plan)) == assigned,
            "#13380: the campaign serves a human's perception exactly when it assigns one a type");
        const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
        auto root = must(cp::CampaignRoot::create(plan, services));
        const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
        eawr::platform::CampaignServiceConfiguration configuration;
        configuration.configure = [&](auto& game) {
            return cp::configure_live_campaign_conflicts(game, *installed.files, installed.loaded.catalog, installed.data, installed.types, plan, space); };
        configuration.restore.configure_session = configuration.configure;
        configuration.restore.content = [space](const auto& conflict) { return space->content(conflict); };
        must(configuration.configure(*root.game()));
        configuration = install_story_runtime(root, installed, plan, services, space, std::move(configuration));
        const auto underworld = installed.player_of(plan, "Underworld");
        gc::SeatId human{};
        for (const auto& seat : installed.options.seats) if (seat.player == underworld) human = seat.seat_id;
        gc::PlanetId ryloth{}, shola{};
        for (const auto& row : plan.locations()) if (row.planet) {
            if (row.original_type == "Ryloth") ryloth = row.planet->id;
            if (row.original_type == "Shola") shola = row.planet->id;
        }
        auto& started = *root.game();
        eawr::sim::EntityId fleet{};
        for (const auto& row : started.galaxy().snapshot()->fleets())
            if (row.owner == underworld && row.orbit == ryloth && !row.members.empty()) fleet = row.id;
        if (!ryloth || !shola || !fleet) throw std::runtime_error("the Underworld has no fleet at Ryloth or Shola is absent");
        std::uint64_t sequence = 0;
        must(started.submit({{started.completed_tick(), human, ++sequence}, gc::MoveFleet{fleet, {ryloth, shola}, {}}}));
        const auto identities = eawr::checkpoint::game_identities(started.galaxy().setup());
        std::vector<std::uint8_t> saved;
        // Plays to the third tick of the battle and asks there. Only the started game is watched and saved on the way.
        const auto play = [&](cp::GameSession& game, const eawr::sim::PartitionExecutor& executor, const bool started_here) {
            Answers out;
            eawr::sim::EntityId answered{};
            for (int i = 0; i < 20000 && !(game.battle() && game.battle()->completed_tick() >= 3); ++i) {
                const auto pending = game.pending_conflict_view(human);
                if (pending && pending->choice_ready && pending->conflict.id != answered) {
                    answered = pending->conflict.id;
                    for (const auto& seat : installed.options.seats)
                        if (seat.player == pending->conflict.invader || seat.player == pending->conflict.defender)
                            must(game.submit({{game.completed_tick(), seat.seat_id, sequence + 1}, gc::BattleChoice{answered, true}}));
                } else if (started_here && !pending && !game.battle() && game.completed_tick() % 60 == 10) { // between two publications
                    watched.states.push_back(game.galaxy().state_sha256() + must(game.galactic_scripts()->script_state_hash()));
                    watched.journal = game.galaxy().record();
                    saved = must(eawr::checkpoint::save_game_checkpoint(game, identities));
                }
                must(game.step(executor));
            }
            if (started_here) watched.instances = game.galactic_scripts()->ai_scheduler().instances().size();
            const auto* conflict = game.conflict();
            expect(game.battle() && conflict && conflict->planet == shola && conflict->invader == underworld,
                "#13380: the Underworld's fleet starts a battle at Shola");
            if (!game.battle() || !conflict) return out;
            const auto ask = game.conflict_parent_queries(cp::BattleLayer::space)(*conflict);
            for (const auto& faction : playable) for (const auto name : {"Human_Test_Planets", "Human_Test_Target"})
                out.rows.push_back(ask(name, static_cast<tt::PlayerId>(installed.player_of(plan, faction))));
            out.galaxy = game.galaxy().state_sha256(); out.tick = game.completed_tick();
            return out;
        };
        const auto first = play(started, eawr::platform::ThreadWorkerAdapter(1), true);
        if (first.rows.size() != 2 * playable.size()) return watched;
        for (std::size_t i = 0; i < playable.size(); ++i) {
            const auto &planets = first.rows[2 * i], &target = first.rows[2 * i + 1];
            if (assigned && playable[i] == "Underworld")
                expect(planets && *planets.value > eawr::script::numeric::LuaNumber(0) && target == eawr::script::numeric::LuaNumber(0),
                    "#13380: the assigned human gets its count of planets, and 0 for a target no human holds");
            else expect(!planets && !target && planets.refusal == eawr::script::foc::GalacticContextAnswer::Refusal::no_profile,
                "#13380: a human without an assigned type gets no number: " + playable[i]);
        }
        if (!assigned) return watched;
        expect(!saved.empty(), "#13380: the fleet saves in transit before the battle");
        if (saved.empty()) return watched;
        for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
            const eawr::platform::ThreadWorkerAdapter executor(workers);
            auto restored = must(eawr::checkpoint::load_game_checkpoint(saved, identities, configuration.restore, executor));
            const auto where = " (" + std::to_string(workers) + " workers)";
            expect(must(eawr::checkpoint::save_game_checkpoint(restored.session, identities)) == saved, "#13380: a load reproduces the save" + where);
            const auto again = play(restored.session, executor, false);
            expect(again.tick == first.tick && again.galaxy == first.galaxy, "#13380: the loaded campaign goes on as the one that ran on" + where);
            expect(again.rows.size() == first.rows.size() && std::equal(again.rows.begin(), again.rows.end(), first.rows.begin(),
                [](const auto& left, const auto& right) { return left.value == right.value; }), "#13380: the same answers after a load" + where);
        }
        return watched;
    };
    const auto without = campaign(false), with = campaign(true);
    expect(!with.states.empty() && with.states == without.states,
        "#13380: the galaxy and the scripts, with their random streams, are those of the campaign without an assigned human");
    expect(with.journal == without.journal, "#13380: no order and no effect comes from the assigned human's perception");
    expect(with.instances == 0 && without.instances == 0, "#13380: no plan or free store script starts");
}

// #13520 (WGA-80): what a battle asks about the galaxy is one answer on every machine. Rebel and Empire, both human, fight at Shola;
// the Underworld, a third human, stays out and buys something at Ryloth meanwhile. One machine goes on, others load the agreed save
// from inside the battle: the question about the Underworld's credits gets the same number on all of them, then and after a second
// purchase. `computer`: a fourth faction is played by the computer; otherwise every player is human.
void battle_galaxy(const bool computer) {
    const std::string label = std::string("#13520 (") + (computer ? "with" : "without") + " a computer player): ";
    const Overlay folder{std::filesystem::current_path() / ("battle-galaxy-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    auto mounts = sandbox_overlay(folder);
    std::filesystem::create_directories(folder.directory / "xml" / "ai" / "perceptualequations");
    write_text(folder.directory / "xml" / "ai" / "perceptualequations" / "battle_galaxy_test.xml",
        "<?xml version=\"1.0\" ?>\n<Equations>\n\t<Battle_Galaxy_Credits>Variable_Self.CreditsUnnormalized</Battle_Galaxy_Credits>\n</Equations>\n");
    Installed installed(mounts, "Sandbox_Equal_Footing_Empire");
    const std::set<std::string> humans{"Rebel", "Empire", "Underworld"};
    auto source = *installed.data.campaign(installed.campaign);
    source.name = installed.campaign = "BattleGalaxyFixture";
    source.locations = source.planets = {"Shola", "Kamino", "Ryloth"};
    source.trade_routes.clear();
    source.home_locations = {{"Rebel", "Shola"}, {"Empire", "Kamino"}, {"Underworld", "Ryloth"}};
    source.starting_active_player = "Rebel";
    // A planet belongs to whoever has forces there: Ryloth gets those the campaign gives the Underworld at its first planet.
    std::string home;
    std::vector<eawr::data::galactic::PlacedType> forces{{"Rebel", "Shola", "Corellian_Corvette"}, {"Empire", "Shola", "Tartan_Patrol_Cruiser"}};
    for (auto row : source.starting_forces) if (row.faction == "Underworld" && (home.empty() || row.location == home)) {
        home = row.location; row.location = "Ryloth"; forces.push_back(std::move(row));
    }
    expect(!home.empty(), label + "the campaign gives the Underworld forces");
    source.starting_forces = std::move(forces);
    source.special_case_production.clear(); source.corruption_level_overrides.clear();
    source.ai_player_control.clear();
    std::string type, played;
    for (const auto& faction : installed.data.factions) {
        if (humans.contains(faction.name)) source.ai_player_control.push_back({faction.name, faction.basic_ai});
        if (faction.name == "Underworld") type = faction.basic_ai;
        else if (played.empty() && !humans.contains(faction.name) && !faction.is_neutral.value_or(false)) played = faction.name;
    }
    expect(!type.empty() && !played.empty(), label + "the data name an AI player type and a fourth faction");
    if (computer) source.ai_player_control.push_back({played, type});
    installed.data.campaigns.push_back(std::move(source));
    for (auto& faction : installed.data.factions) faction.multiplayer_campaign_heroes.clear();

    installed.options.mode = cp::CampaignSetupMode::multiplayer;
    installed.options.solo_reference_human.reset();
    installed.options.pause_policy = gc::PausePolicy::admit_all();
    gc::SeatControlSetup control;
    for (auto& seat : installed.options.seats) {
        const bool human = humans.contains(installed.options.players.at(seat.player - 1).faction);
        seat.kind = human ? gc::SeatKind::human : gc::SeatKind::ai; seat.human_side_id = human ? seat.player : 0;
        if (human) control.teams.push_back({seat.player, {seat.seat_id}, false});
        gc::FactionController row; row.player = seat.player;
        row.kind = human ? gc::FactionControl::human : gc::FactionControl::ai;
        control.controllers.push_back(row);
    }
    installed.options.seat_control = std::move(control);

    const auto plan = installed.plan();
    expect(cp::galactic_ai_selects_any_player(installed.data, plan) == computer, label + "the campaign has the players of its case");
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    eawr::platform::CampaignServiceConfiguration configuration;
    configuration.configure = [&](auto& game) {
        return cp::configure_live_campaign_conflicts(game, *installed.files, installed.loaded.catalog, installed.data, installed.types, plan, space); };
    configuration.restore.configure_session = configuration.configure;
    configuration.restore.content = [space](const auto& conflict) { return space->content(conflict); };
    must(configuration.configure(*root.game()));
    configuration = install_story_runtime(root, installed, plan, services, space, std::move(configuration));
    auto& running = *root.game();
    const auto identities = eawr::checkpoint::game_identities(running.galaxy().setup());
    const auto rebel = installed.player_of(plan, "Rebel"), empire = installed.player_of(plan, "Empire"), outside = installed.player_of(plan, "Underworld");
    gc::PlanetId shola{}, ryloth{};
    for (const auto& row : plan.locations()) if (row.planet) {
        if (row.original_type == "Shola") shola = row.planet->id;
        if (row.original_type == "Ryloth") ryloth = row.planet->id;
    }
    if (!shola || !ryloth) throw std::runtime_error("the battle galaxy fixture misses a planet");

    const eawr::platform::ThreadWorkerAdapter one(1);
    std::uint64_t sequence{};
    const auto order = [&](cp::GameSession& game, const gc::PlayerId player, gc::CommandPayload payload) { // a seat has its player's number
        must(game.submit({{game.completed_tick(), gc::SeatId{player}, ++sequence}, std::move(payload)}));
    };
    const auto credits = [&](const cp::GameSession& game) {
        const auto snapshot = game.galaxy().snapshot();
        for (const auto& row : snapshot->player_economy()->players) if (row.player == outside) return row.credits;
        throw std::runtime_error("the staying player has no account");
    };
    const auto ask = [&](cp::GameSession& game) {
        return game.conflict_parent_queries(cp::BattleLayer::space)(*game.conflict())("Battle_Galaxy_Credits", static_cast<tt::PlayerId>(outside));
    };

    must(running.step(one));
    cp::ConflictRecord record;
    record.id = running.galaxy().next_entity_id(); record.planet = shola; record.invader = rebel; record.defender = empire;
    record.map_identity = installed.data.planet("Shola")->space_tactical_map;
    record.tactical.content_identity = plan.galaxy().content_identity;
    record.tactical.first_free_entity_id = record.id + 1;
    for (const auto& seat : running.galaxy().snapshot()->seats()) if (seat.active)
        record.seats.push_back({seat.seat_id, seat.player == rebel || seat.player == empire ? seat.player : 0});
    for (const auto& fleet : running.galaxy().snapshot()->fleets()) if (fleet.orbit == record.planet)
        for (const auto& member : fleet.members) record.forces.push_back({member.id, member.type, fleet.owner, fleet.id});
    std::sort(record.forces.begin(), record.forces.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    must(running.queue_conflict(record, {cp::ConflictRoute::vote, false}));
    bool chosen{};
    for (int i = 0; i < 2000 && !(running.battle() && running.battle()->completed_tick() >= 3); ++i) {
        const auto pending = running.pending_conflict_view(gc::SeatId{rebel});
        if (!chosen && pending && pending->choice_ready) {
            chosen = true;
            for (const auto player : {rebel, empire}) order(running, player, gc::BattleChoice{record.id, true});
        }
        must(running.step(one));
    }
    expect(running.battle() && running.conflict(), label + "the two humans fight");
    if (!running.battle() || !running.conflict()) return;
    const auto at_entry = ask(running);
    expect(at_entry && *at_entry.value == eawr::script::numeric::from_fixed(credits(running)), label + "the battle asks about the galaxy it was entered from");

    // The staying player buys the first thing its planet sells it.
    std::optional<gc::ProductionCommand> bought;
    const auto full = credits(running);
    std::map<std::string, std::size_t> refused; // why, for the report of a purchase that never came
    std::vector<gc::ProductionCommand> offers;
    for (const auto& planet : running.galaxy().snapshot()->production()->planets) if (planet.planet == ryloth)
        for (const auto& offer : planet.offers)
            if (offer.price.raw() > 0 && offer.price <= full) offers.push_back({ryloth, offer.type, gc::ProductionAction::buy, offer.domain, 0});
    for (const auto& offer : offers) {
        order(running, outside, offer);
        const auto tick = must(running.step(one));
        for (const auto& note : tick.diagnostics) ++refused[note.message];
        for (const auto& event : tick.galaxy->events()) if (event.kind == gc::GalacticEventKind::command_rejected)
            ++refused["event reason " + std::to_string(static_cast<int>(event.reason)) + " value " + std::to_string(event.value)];
        if (!running.battle()) break;
        if (credits(running) < full) { bought = offer; break; }
    }
    std::string why;
    for (const auto& [text, count] : refused) why += "; " + std::to_string(count) + "x " + text;
    expect(bought.has_value() && running.battle(), label + "the staying player's purchase is paid during the battle (" + std::to_string(offers.size())
        + " offers, battle " + (running.battle() ? "on" : "over") + why + ")");
    if (!bought || !running.battle()) return;
    expect(ask(running).value == at_entry.value, label + "an order outside the battle does not move the galaxy the battle asks about");

    order(running, rebel, gc::SaveRequest{1, false, false, false});
    const auto saving = must(running.step(one));
    expect(std::any_of(saving.save_events.begin(), saving.save_events.end(), [](const auto& event) { return event.kind == gc::GalacticEventKind::save_requested; }),
        label + "the save is agreed");
    const auto saved = must(eawr::checkpoint::save_game_checkpoint(running, identities));

    struct Row { std::optional<eawr::script::numeric::LuaNumber> answer; std::string hash; };
    const auto next_order = sequence;
    const auto follow = [&](cp::GameSession& game, const eawr::sim::PartitionExecutor& executor) {
        sequence = next_order;
        std::vector<Row> rows;
        rows.push_back({ask(game).value, {}});
        order(game, outside, *bought);
        for (int i = 0; i < 8 && game.battle(); ++i) {
            auto hash = must(game.step(executor)).state_hash.get();
            rows.push_back({game.battle() ? ask(game).value : std::nullopt, std::move(hash)});
        }
        return rows;
    };
    const auto first = follow(running, one);
    expect(first.size() == 9 && first.front().answer, label + "the battle goes on after the save");
    for (const std::size_t workers : {1U, 2U, 4U, 8U}) {
        const auto where = " (" + std::to_string(workers) + " workers)";
        const eawr::platform::ThreadWorkerAdapter executor(workers);
        auto loaded = must(eawr::checkpoint::load_game_checkpoint(saved, identities, configuration.restore, executor));
        expect(must(eawr::checkpoint::save_game_checkpoint(loaded.session, identities)) == saved, label + "a load reproduces the save" + where);
        const auto again = follow(loaded.session, executor);
        expect(again.size() == first.size(), label + "the loaded battle goes on as long" + where);
        for (std::size_t i = 0; i < std::min(first.size(), again.size()); ++i) {
            expect(again[i].answer == first[i].answer, label + "the machine that loaded gets the same number, step " + std::to_string(i) + where);
            expect(again[i].hash == first[i].hash, label + "the machine that loaded has the same state, step " + std::to_string(i) + where);
        }
    }
}

// The Underworld tutorial, a campaign of its own (Tutorial_Underworld), played from its start as a player plays it: once the
// opening speech hands over the controls, the Defiler at Ryloth goes to Mandalore_Prologue and opens the corruption menu
// there, piracy is chosen (Tyber Zann's prologue company at Ryloth qualifies it), and the prologue's space piracy mission is
// played to its end, which must be a win that corrupts Mandalore_Prologue and moves the tutorial on.
void story_tutorial(const int minutes) {
    const Installed installed(base_mounts(), "Tutorial_Underworld");
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    install_story_runtime(root, installed, plan, services, space);
    eawr::platform::ThreadWorkerAdapter executor(1);
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    Walk walk(*root.game(), human, installed.player_of(plan, "Underworld"), executor);
    const auto names = tactical_type_names(installed);
    walk.type_names = &names;
    walk.plot = "Story_Campaign_Underworld_Tutorial.xml";
    walk.saboteur = "Underworld_Saboteur_Exec_Demo";
    // The mission's objectives: disable the Venator's engines, then bring Tyber Zann's boarding shuttle to it.
    walk.errands.push_back({"TYBER_ZANN_BOARDING_SHUTTLE_PROLOGUE", "HUTT_REFURBISHED_VENATOR", {}});
    for (const auto& location : plan.locations()) if (location.planet) walk.planets.emplace(location.original_type, location.planet->id);
    for (const auto& binding : plan.type_bindings()) walk.types.emplace(binding.original_type, binding.id);
    const auto report = [&] {
        for (const auto& line : walk.refused) std::cerr << "  refused: " << line << '\n';
        for (const auto& line : walk.battles) std::cerr << "  " << line << '\n';
    };
    using Type = gc::corruption_fixture::Type;
    // WST-140: the HUD's own STORY_GENERIC names, as the viewer sends them: a mouse press, and a press on a planet's fleet icon.
    const auto press = [&](std::string_view token) {
        expect(walk.game.story_engine() && std::ranges::binary_search(walk.game.story_engine()->click_listeners(), std::string(token)),
            "the tutorial listens for " + std::string(token));
        walk.submit(gc::GuiClick{std::string(token)});
    };
    if (!walk.event("Underworld_Tutorial_Unlock_Controls_00")) return report();
    // The opening state spawns Urai Fen's team on Ryloth's surface and assembles it: the team is lifted into a fleet of its own
    // in Ryloth's orbit (WST-98). The Defiler starts in orbit, as its unit always spawns there (WGS-80).
    const auto in_orbit = [&](std::string_view type) {
        const auto at = walk.holders(type);
        return at.size() == 1 && at.front().fleet && !at.front().transit && at.front().planet == walk.planets.at("Ryloth");
    };
    expect(in_orbit("Urai_Fen"), "the tutorial's opening Assemble_Fleet lifts Urai Fen's team into orbit at Ryloth");
    expect(in_orbit(walk.saboteur), "the tutorial's Defiler starts in orbit at Ryloth");
    std::cerr << "  tutorial: controls handed over at tick " << walk.game.completed_tick() << "; Urai Fen "
              << (in_orbit("Urai_Fen") ? "in orbit" : "not in orbit") << ", Defiler " << (in_orbit(walk.saboteur) ? "in orbit" : "not in orbit")
              << " at Ryloth\n";
    // WST-146: the opening's TUTORIAL_PLAYER makes the Underworld's player the tutorial player.
    {
        const auto* control = walk.game.galaxy().snapshot()->control();
        expect(walk.reached("Underworld_Tutorial_Demo_Set_Tutorial_Mode") && control
            && std::ranges::any_of(control->players, [&](const auto& row) { return row.player == walk.player && row.tutorial; })
            && std::ranges::none_of(control->players, [&](const auto& row) { return row.player != walk.player && row.tutorial; }),
            "the opening makes the Underworld's player, and only it, the tutorial player");
    }
    press(st::click_generic); press(st::start_fleet_drag_generic);
    expect(walk.event("Underworld_Tutorial_Flash_Defiler_Remove", 30) && walk.event("Underworld_Tutorial_Flash_Spread_Corruption_Slot_Remove", 30),
        "the Defiler's drag takes the lesson's flashes away");
    // The entry event is perpetual (it arms again once it fires): the dialog event it leads to becomes active instead.
    if (!walk.send(walk.saboteur, "Mandalore_Prologue") || !walk.until([&] {
            return walk.game.story_engine()->active(walk.plot, "Underworld_Tutorial_Open_Corruption_Dialog"); }, 600,
            "the Saboteur's entry at Mandalore opens the corruption lesson")) return report();
    // The menu raises corruption_dialog; the lesson locks the controls, speaks, and frees them; the player's press on the
    // piracy option takes its highlight away.
    walk.before_choice = [&] {
        if (!walk.event("Underworld_Tutorial_Open_Corruption_Dialog", 30)) return false;
        expect(walk.reached("Underworld_Tutorial_Lock_Controls_For_Corruption_Menu") && walk.reached("Underworld_Tutorial_Highlight_Piracy_Option"),
            "the corruption lesson locks the controls and highlights piracy");
        if (!walk.event("Underworld_Tutorial_Unlock_Controls_For_Corruption_Menu", 3000)) return false;
        press(st::click_generic);
        return walk.event("Underworld_Tutorial_Highlight_Piracy_Option_Remove", 30);
    };
    const bool chosen = walk.corrupt(Type::piracy, "Mandalore_Prologue");
    walk.before_choice = nullptr;
    if (!chosen) return report();
    if (!walk.until([&] { return walk.game.battle() != nullptr; }, 3000, "the tutorial's piracy battle starts")) return report();
    const auto field = [&](std::string_view when) {
        const auto* battle = walk.game.battle();
        if (!battle) return;
        std::map<std::string, int> count;
        for (const auto& unit : battle->units())
            if (unit.owner != 0) ++count["player " + std::to_string(unit.owner) + " " + walk.type_name(unit.type_id)];
        for (const auto& [what, n] : count) std::cerr << "  " << when << ": " << n << " x " << what << '\n';
    };
    field("at the start");
    const auto played = walk.until([&] { return walk.result.has_value(); }, minutes * 60 * 30, "the tutorial's piracy mission ends");
    if (!played) field("still there");
    expect(std::find(walk.presented.begin(), walk.presented.end(), "ADD_OBJECTIVE") != walk.presented.end(),
        "the tutorial's piracy mission's objectives appear");
    expect(played && walk.result->winner == walk.player, "the tutorial's piracy mission is played to a win");
    expect(walk.problems.empty(), "the tutorial's piracy mission raises no error");
    std::cerr << "  tutorial piracy: " << walk.orders << " orders, " << walk.battle_ticks << " battle ticks\n";
    for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
    for (const auto& line : walk.problems) std::cerr << "  tutorial piracy: " << line << '\n';
    if (played && walk.result->winner == walk.player) {
        expect(walk.until([&] { return walk.corruption("Mandalore_Prologue") == Type::piracy; }, 3000, "Mandalore_Prologue is corrupted with piracy"),
            "the won piracy mission corrupts Mandalore_Prologue");
        // WST-141: the corruption the won mission begins raises increase_corruption, and the lesson's block after it runs
        // (Mandalore relocked, the droid log and market locks, the planet lock, Urai Fen's respawn, the controls locked) up to
        // the black-market lesson's unlock.
        expect(walk.event("Underworld_Tutorial_Relock_Mandalore_After_Piracy", 3000), "the begun corruption relocks Mandalore_Prologue");
        for (const auto* name : {"Underworld_Tutorial_Lock_Droid_Log_For_Tutorial_01", "Underworld_Tutorial_Lock_Market_Close_For_Tutorial_01",
                 "Underworld_Tutorial_Demo_Lock_Planet_Selection_After_Mandalore", "Underworld_Tutorial_Force_Urai_Respawn_After_Mandalore_Corruption",
                 "Underworld_Tutorial_Lock_Controls_After_Piracy_Mission"})
            expect(walk.reached(name), std::string(name) + " follows the relock");
        // WST-143: the stock team type resolves, so Urai Fen's forced respawn is applied, never refused.
        expect(std::none_of(walk.refused.begin(), walk.refused.end(), [](const auto& row) { return row.find("FORCE_RESPAWN") != std::string::npos; }),
            "Urai Fen's forced respawn names a known type");
        expect(walk.event("Underworld_Tutorial_Corruption_Increased_On_Mandalore", 3000), "Mandalore_Prologue's corruption completes");
        expect(walk.event("Underworld_Tutorial_Unlock_Controls_For_Defiler_To_Black_Market", 3000),
            "the black-market lesson hands the controls back");
    }
    report();
}

// Kessel's optional piracy mission, reached as a player reaches it after Mission 7: a Saboteur at Kessel corrupts it with
// piracy while IG-88 serves the Underworld, and the mission is played to its end, which must be a win that corrupts Kessel.
// The overlay starts IG-88's company and a Saboteur at Ryloth with credits for the corruption; in the stock plot Mission 1
// does not start and Kessel's corruption lock (held until Act II) is open. The map's Rebel copy of the defences stays out of
// the battle, so the script's win check counts only the Empire's (BHR-09).
void story_kessel(const int minutes) {
    const Overlay folder{std::filesystem::current_path() / ("story-kessel-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    std::filesystem::create_directories(folder.directory / "xml");
    {
        const auto plain = std::make_shared<const eawr::vfs::Vfs>(must(eawr::vfs::Vfs::mount(base_mounts())));
        auto campaigns = read_text(*plain, "data/xml/campaigns_underworld_story.xml");
        const std::string ryloth = "Underworld, Ryloth, Tyber_Zann_Team_No_Peacebringer";
        const auto at = campaigns.find(ryloth);
        if (at == std::string::npos) throw std::runtime_error("Tyber's starting force is not where the test expects it");
        campaigns.replace(at, ryloth.size(), ryloth + " </Starting_Forces>\n\t\t<Starting_Forces> Underworld, Ryloth, IG88_Team"
            " </Starting_Forces>\n\t\t<Starting_Forces> Underworld, Ryloth, Underworld_Saboteur_Team");
        const std::string credits = "<Starting_Credits> Underworld,  0 </Starting_Credits>";
        const auto paid = campaigns.find(credits);
        if (paid == std::string::npos) throw std::runtime_error("the Underworld's starting credits are not where the test expects them");
        campaigns.replace(paid, credits.size(), "<Starting_Credits> Underworld,  5000 </Starting_Credits>");
        write_text(folder.directory / "xml" / "campaigns_underworld_story.xml", campaigns);
        // The stock plot, with Mission 1's tactical start turned into a flag and Kessel's corruption lock opened: the plot
        // still reveals Kessel at the start (corruption needs a discovered planet, WGCH-213).
        auto plot = read_text(*plain, "data/xml/story_campaign_underworld.xml");
        const auto span = [&](std::string_view name) {
            const auto from = plot.find("<Event Name=\"" + std::string(name) + "\">");
            const auto to = from == std::string::npos ? from : plot.find("</Event>", from);
            if (to == std::string::npos) throw std::runtime_error(std::string(name) + " is not in the installed plot");
            return std::pair{from, to};
        };
        {
            const auto [from, to] = span("Lock_Corruption_Kessel");
            const std::string locked = "<Reward_Param2>1</Reward_Param2>";
            const auto at = plot.find(locked, from);
            if (at == std::string::npos || at > to) throw std::runtime_error("Kessel's corruption lock is not where the test expects it");
            plot.replace(at, locked.size(), "<Reward_Param2>0</Reward_Param2>");
        }
        {
            const auto [from, to] = span("Underworld_ActI_M01_Load");
            const auto reward = plot.find("<Reward_Type>LINK_TACTICAL</Reward_Type>", from);
            const auto prereq = plot.find("<Prereq>", from);
            if (reward == std::string::npos || prereq == std::string::npos || reward > prereq || prereq > to)
                throw std::runtime_error("Mission 1's start is not where the test expects it");
            plot.replace(reward, prereq - reward, "<Reward_Type>SET_FLAG</Reward_Type>\n\t\t<Reward_Param1>Test_Mission_01_Skipped</Reward_Param1>\n"
                "\t\t<Reward_Param2>1</Reward_Param2>\n\t\t");
        }
        // Kuat revealed at the start: the only planets within a fleet's reach of Kessel are Kuat, Felucia and the Maw, and a
        // path does not cross an unrevealed planet.
        const auto story_end = plot.rfind("</Story>");
        if (story_end == std::string::npos) throw std::runtime_error("the installed plot has no end");
        plot.insert(story_end, event("Test_Reveal_Kuat", "STORY_ELAPSED", {"0"}, "REVEAL_PLANET", {"Kuat", "1"}));
        write_text(folder.directory / "xml" / "story_campaign_underworld.xml", plot);
    }
    auto layered = base_mounts();
    layered.insert(layered.begin(), {"story-kessel-overlay", folder.directory, "data", {}});
    const Installed installed(layered);
    const auto plan = installed.plan();
    const auto services = must(cp::prepare_live_campaign_services(*installed.files, installed.loaded.catalog, installed.data, installed.types, plan, "Normal_Default"));
    auto root = must(cp::CampaignRoot::create(plan, services));
    const auto space = must(cp::prepare_stock_space_entry(*installed.files, installed.loaded.catalog, installed.data, installed.types, *root.plan()));
    must(cp::configure_live_campaign_conflicts(root, *installed.files, installed.loaded.catalog, installed.data, installed.types, space));
    eawr::platform::ThreadWorkerAdapter executor(1);
    gc::SeatId human{};
    for (const auto& seat : installed.options.seats) if (seat.kind == gc::SeatKind::human) human = seat.seat_id;
    Walk walk(*root.game(), human, installed.player_of(plan, "Underworld"), executor);
    const auto names = tactical_type_names(installed);
    walk.type_names = &names;
    walk.leaders.push_back("ig-2000");
    walk.defences_first = true;
    walk.leader_retreat = 0.35;
    walk.escort_shield_rest = true;
    walk.hold_start = true;
    walk.hold_limit = 3600;
    walk.area_abilities = {{"IG-2000", tt::AbilityKind::corrupt_systems}, {"STARVIPER_SQUADRON", tt::AbilityKind::buzz_droids}};
    walk.fight_abilities = {{"CRUSADER_GUNSHIP", tt::AbilityKind::laser_defense}};
    walk.pad_build = "UC_Underworld_Defense_Satellite_Plasma";
    for (const auto& location : plan.locations()) if (location.planet) walk.planets.emplace(location.original_type, location.planet->id);
    for (const auto& binding : plan.type_bindings()) walk.types.emplace(binding.original_type, binding.id);
    const auto report = [&] {
        for (const auto& line : walk.refused) std::cerr << "  refused: " << line << '\n';
        for (const auto& line : walk.battles) std::cerr << "  " << line << '\n';
    };
    using Type = gc::corruption_fixture::Type;
    if ((!walk.send("Underworld_Saboteur", "Kessel") || !walk.corrupt(Type::piracy, "Kessel"))) return report();
    if (!walk.until([&] { return walk.game.battle() != nullptr; }, 3000, "the Kessel piracy battle starts")) return report();
    if (const auto* battle = walk.game.battle()) {
        std::map<std::string, int> start;
        for (const auto& unit : battle->units())
            if (unit.owner != 0) ++start["player " + std::to_string(unit.owner) + " " + walk.type_name(unit.type_id)];
        for (const auto& [what, count] : start) std::cerr << "  at the start: " << count << " x " << what << '\n';
    }
    const auto played = walk.until([&] { return walk.result.has_value(); }, minutes * 60 * 30, "the Kessel piracy mission ends");
    if (!played)
        if (const auto* battle = walk.game.battle()) {
            std::map<std::string, int> left;
            for (const auto& unit : battle->units())
                if (unit.owner != 0) ++left["player " + std::to_string(unit.owner) + " " + walk.type_name(unit.type_id)];
            for (const auto& [what, count] : left) std::cerr << "  still there: " << count << " x " << what << '\n';
        }
    expect(std::find(walk.presented.begin(), walk.presented.end(), "ADD_OBJECTIVE") != walk.presented.end(),
        "the Kessel piracy mission's objectives appear");
    expect(played && walk.result->winner == walk.player, "the Kessel piracy mission is played to a win");
    expect(walk.problems.empty(), "the Kessel piracy mission raises no error");
    if (played && walk.result->winner == walk.player)
        expect(walk.until([&] { return walk.corruption("Kessel") == Type::piracy; }, 3000, "Kessel is corrupted with piracy"),
            "the won piracy mission corrupts Kessel");
    std::cerr << "  Kessel piracy: " << walk.orders << " orders, " << walk.battle_ticks << " battle ticks\n";
    for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
    for (const auto& line : walk.problems) std::cerr << "  Kessel piracy: " << line << '\n';
    report();
}
} // namespace

int main(int argc, char** argv) {
    try {
        check_original_raises_too();
        const std::string only = argc > 1 ? argv[1] : "";
        if (only.empty() || only == "battle") { story_battle(true); story_battle(false); }
        if (only == "change_owner") story_change_owner();
        if (only == "sandbox") { sandbox_battle(); human_perception(); }
        if (only == "battle_galaxy") { battle_galaxy(false); battle_galaxy(true); }
        if (only.empty() || only == "walk") story_walk(true);
        if (only == "mandalore") story_walk(false, true); // the first space battle, played to its end
        if (only == "bespin") story_walk(true, false, true); // the walk to mission 7, then the Bespin piracy story mission played
        if (only == "tutorial") story_tutorial(argc > 2 ? std::stoi(argv[2]) : 30); // the Underworld tutorial's piracy mission
        if (only == "kessel") story_kessel(argc > 2 ? std::stoi(argv[2]) : 30);
        if (only.empty()) story_walk(false);
        // Without arguments each stock mission runs two minutes. `missions` plays the three to their end, `m02`, `m09` or `m12`
        // one of them, `m12pool` Kuat with four fleets, each for at most 30 minutes or the given number.
        const int minutes = argc > 2 ? std::stoi(argv[2]) : 30;
        const bool play = !only.empty();
        const auto mission = [&](std::string_view key) { return only.empty() || only == "missions" || only == key; };
        // MIS-C11: Yavin with Ryloth's starting squadrons and an Interceptor IV, which then carries Tyber.
        if (mission("m02")) stock_mission({"Mission 2 (Yavin)", "Underworld_ActI_M02_Start", "Yavin", "Tyber_Zann_Team_No_Peacebringer",
            {"StarViper_Squadron", "StarViper_Squadron", "StarViper_Squadron", "Skipray_Squadron", "Skipray_Squadron", "Skipray_Squadron",
                "Interceptor4_Frigate"}, {"UM01_MERCHANT_FREIGHTER", "Empire_Pirate_Frigate"}}, minutes, play);
        if (mission("m09")) stock_mission({"Mission 9 (Carida)", "Underworld_ActII_M09_Start", "Carida", "Tyber_Zann_Team_No_Peacebringer",
            {"Vengeance_Frigate", "Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship", "Crusader_Gunship", "Crusader_Gunship",
                "Crusader_Gunship", "Interceptor4_Frigate", "Interceptor4_Frigate", "Interceptor4_Frigate"}, {}, std::nullopt, {}, {}, 1800, 2000}, minutes, play);
        // WGT-19: the Peacebringer carries Tyber and counts nothing; the Kedalbe and the six frigates count 20, as on retail's HUD.
        if (mission("m12")) stock_mission({"Mission 12 (Kuat)", "Underworld_ActII_M12_Start", "Kuat", "Tyber_Zann_Team",
            {"Kedalbe_Battleship", "Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship", "Crusader_Gunship", "Interceptor4_Frigate",
                "Interceptor4_Frigate"}, {}, 20U, "the Super Star Destroyer stage", {"OBJECTIVE_COMPLETE TEXT_UW_ACT03_M12_GOAL_16",
                "OBJECTIVE_COMPLETE TEXT_UW_ACT03_M12_GOAL_03", "ADD_OBJECTIVE TEXT_UW_ACT03_M12_GOAL_01"}}, minutes, play);
        // MIS-C6, Kuat as a player who brings four of the walk's fleets plays it: the population cap fields 25 and the rest waits
        // in the reinforcement pool, which replaces each loss; the boarding shuttle waits until its way is clear. Played to the
        // Super Star Destroyer stage, as `m12`.
        if (only == "m12pool") {
            MissionCase pool{"Mission 12 (Kuat), four fleets", "Underworld_ActII_M12_Start", "Kuat", "Tyber_Zann_Team"};
            for (int fleet = 0; fleet < 4; ++fleet)
                for (const auto ship : {"Kedalbe_Battleship", "Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship", "Crusader_Gunship",
                         "Interceptor4_Frigate", "Interceptor4_Frigate"}) pool.escort.push_back(ship);
            pool.stage_name = "the Super Star Destroyer stage";
            pool.stage = {"OBJECTIVE_COMPLETE TEXT_UW_ACT03_M12_GOAL_16", "OBJECTIVE_COMPLETE TEXT_UW_ACT03_M12_GOAL_03",
                "ADD_OBJECTIVE TEXT_UW_ACT03_M12_GOAL_01"};
            pool.hold_errand = true;
            pool.rally_objective = "TEXT_UW_ACT03_M12_GOAL_01"; pool.rally_ship = "ECLIPSE_SUPER_STAR_DESTROYER";
            pool.skip_intro = true;
            stock_mission(pool, minutes, true);
        }
        // The mission's last goal (WST-39): once the Super Star Destroyer is there the test destroys what the story counts.
        if (only == "m12end") stock_mission({"Mission 12 (Kuat), cleared", "Underworld_ActII_M12_Start", "Kuat", "Tyber_Zann_Team",
            {"Kedalbe_Battleship", "Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship", "Crusader_Gunship", "Interceptor4_Frigate",
                "Interceptor4_Frigate"}, {}, std::nullopt, {}, {}, 0, 0, "UM12_Super_Star_Destroyer",
            {"Underworld_Mission_12_Completed", "Underworld_Wins_The_Game"}}, minutes, play);
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
