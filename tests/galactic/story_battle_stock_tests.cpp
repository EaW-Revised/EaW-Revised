#include "../support/env.hpp"
#include "../support/result.hpp"
#include "../support/temp_dir.hpp"
#include "../presentation/galactic/stock_hero_place.hpp"
#include "galactic_support.hpp"
#include "galactic/map_input.hpp"
#include "eawr/battle/start.hpp"
#include "eawr/campaign/live_conflict.hpp"
#include "eawr/campaign/live_setup.hpp"
#include "eawr/campaign/planet_economy.hpp"
#include "eawr/campaign/setup.hpp"
#include "eawr/campaign/space_entry.hpp"
#include "eawr/campaign/standalone_replay.hpp"
#include "eawr/data/galactic/galactic_data.hpp"
#include "eawr/data/xml.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/foc/tactical_ai.hpp"
#include "eawr/sim/tactical/replay.hpp"
#include "eawr/units/unit_tables_galactic.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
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
    std::shared_ptr<const eawr::vfs::Vfs> files;
    eawr::data::LoadResult loaded;
    eawr::data::galactic::GalacticData data;
    eawr::units::GalacticTypeTable types;
    cp::CampaignSetupOptions options;
    explicit Installed(const std::vector<eawr::vfs::MountSpec>& mounts)
        : files(std::make_shared<const eawr::vfs::Vfs>(must(eawr::vfs::Vfs::mount(mounts)))),
          loaded(must(eawr::data::load_catalog(*files, eawr::data::Profile::foc))),
          data(must(eawr::data::galactic::load_galactic_data(*files, loaded.catalog))),
          types(eawr::units::galactic_type_table(loaded.catalog)) {
        const auto* source = data.campaign(campaign_name);
        if (!source) throw std::runtime_error("installed story campaign missing");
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
        return must(cp::plan_live_campaign_setup(*files, data, types, campaign_name, options, "Normal_Default"));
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

// `tiny`: replace the mission's own plot with three events (hold ordinary victory, then win after three seconds, then
// set the win flag on STORY_VICTORY) and no script, so the battle ends by itself.
std::vector<eawr::vfs::MountSpec> overlay(const Overlay& folder, bool tiny) {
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
            "<?xml version=\"1.0\" ?>\n<Story_Mode_Plots>\n\t<Active_Plot>Story_Underworld_M02_SPACE.xml</Active_Plot>\n</Story_Mode_Plots>\n");
        write_text(folder.directory / "xml" / "story_underworld_m02_space.xml", "<?xml version=\"1.0\" ?>\n<Story>\n"
            + event("Tiny_Begin", "STORY_ELAPSED", {"0"}, "ENABLE_VICTORY", {"0"})
            + event("Tiny_Win", "STORY_ELAPSED", {"3"}, "VICTORY", {"Underworld"})
            + event("Tiny_Flag", "STORY_VICTORY", {"Underworld"}, "SET_FLAG", {"Underworld_Mission_02_Win", "1"})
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
    bool battled{}, held{}, blocked{}, ended{};
    std::optional<cp::BattleResult> result;
    int after_end = 0;
    std::uint64_t sequence = 1, reported_line = 0, speech_reports = 0;
    // The stock mission: Escape during the intro, once its first speech line has been heard (WST-122).
    std::optional<std::uint64_t> escaped_at, objectives_at;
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
                }
        if (const auto* battle = game->battle()) {
            battled = true;
            held = held || battle->story_world().victory_waits > 0;
            const auto& blocks = battle->story_world().retreat_blocked;
            blocked = blocked || (std::binary_search(blocks.begin(), blocks.end(), rebel) && std::binary_search(blocks.begin(), blocks.end(), underworld));
            if (!tiny && battle->completed_tick() > 3600) break;
        }
        if (tick.result) { result = tick.result; ended = true; }
        if (ended) ++after_end;
    }
    const auto seen = [&](std::string_view type) { return std::find(presented.begin(), presented.end(), type) != presented.end(); };
    expect(battled, "WST-50: the LINK_TACTICAL queues the story battle and the battle is entered");
    expect(held, "WGS-18: the mission plot holds ordinary victory (ENABLE_VICTORY 0)");
    const auto& story = *game->story_engine();
    if (tiny) {
        expect(ended && result && result->winner == underworld, "WGS-130: the plot's VICTORY ends the battle for the Underworld");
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

// The space missions' plots, replaced by ones that win after three seconds (and set the mission's win flag, as the stock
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
    tiny("Underworld_M09_SPACE", "Underworld_Mission_09_Win");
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

// The local player's side of the session: every order goes in as the viewer sends it; story speech ends as soon as it starts,
// a battle prompt is answered (Fight for a forced battle, otherwise Resolve) and a battle summary is acknowledged.
struct Walk {
    Walk(cp::GameSession& session, gc::SeatId local, gc::PlayerId owner, const eawr::platform::ThreadWorkerAdapter& workers)
        : game(session), seat(local), player(owner), executor(workers) {}
    cp::GameSession& game;
    gc::SeatId seat;
    gc::PlayerId player;
    const eawr::platform::ThreadWorkerAdapter& executor;
    std::map<std::string, gc::PlanetId> planets;
    std::map<std::string, gc::TypeId> types;
    std::vector<std::string> market_items; // a black market item's id is its position here, from one
    std::uint64_t sequence{};
    eawr::sim::EntityId answered{}, acknowledged{};
    std::uint64_t begun{}; // the land mission whose Begin was pressed (WST-123)
    std::vector<std::string> refused, presented, battles;
    std::optional<cp::BattleResult> result;
    std::uint64_t battle_ticks{};
    std::function<void()> on_tick; // a check that watches every battle tick
    std::vector<std::string> problems; // error diagnostics and script errors, each once
    std::vector<std::string> battle_notes; // every distinct battle script report, for the battle log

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
    std::vector<eawr::sim::math::Vec3> sweep;
    std::map<eawr::sim::EntityId, eawr::sim::math::Vec3> defences;
    eawr::sim::EntityId focus_target{};
    std::uint64_t battle_line{}, battle_line_until{}, battle_line_reported{}; // the battle speech line heard now (WST-121)
    std::vector<eawr::sim::math::Vec3> dangers; // armed enemies Tyber had to keep clear of: the search avoids them
    std::set<eawr::sim::EntityId> visited;      // still, unarmed objects a player has flown up to and looked at
    std::uint64_t next_reinforcement{};
    std::size_t pool_before{};
    std::map<eawr::sim::EntityId, eawr::sim::math::Vec3> home; // where each of the player's ships was first seen
    // What a mission's objective text tells the player to do with a unit: the unit type, and the type it is sent to. Kuat:
    // "capture the Eclipse" with the boarding shuttle.
    std::vector<std::pair<std::string, std::string>> errands{{"UM12_BOARDING_SHUTTLE", "ECLIPSE_SUPER_STAR_DESTROYER"}};
    // The ships the story names as the one to beat, which a player's fleet concentrates on when it is in view. Carida: Thrawn's
    // flagship (damaging it brings Bossk over).
    // Bespin's piracy mission: the convoys' Tibanna gas shuttles (Imperial landing craft, or freighters when the Rebels defend).
    std::vector<std::string> priorities{"ADMONITOR_STAR_DESTROYER_NO_ENGINE_HARDPOINT", "IMPERIAL_LANDING_CRAFT", "MERCHANT_FREIGHTER"};
    // What an objective tells the player to do at the place the mission marks on the radar: the unit type, which flies to the
    // marked place and switches the ability on there, then stays. It is there when the mission takes the blip away, or within
    // 140 m on the map. Bespin: "activate the Interdictor at the designated location".
    std::vector<std::pair<std::string, tt::AbilityKind>> marked_jobs{{"INTERDICTOR_CRUISER", tt::AbilityKind::interdict}};
    struct Job { std::string blip; eawr::sim::math::Vec3 spot; bool done{}; };
    std::map<eawr::sim::EntityId, Job> jobs; // each unit's marked place, kept when the mission takes the blip away
    std::uint64_t job_report{};
    struct Seen { std::string type; double health{}; };
    std::map<eawr::sim::EntityId, Seen> fleet; // the player's ships at the last look, for the report of losses
    std::uint64_t next_look{};
    struct Standing { std::string order; std::uint64_t since{}; };
    std::map<eawr::sim::EntityId, Standing> standing; // each unit's last order, re-given only when it changes or goes stale
    std::size_t orders{};
    std::vector<std::string> battle_log;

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
            blips.clear(); sweep.clear(); standing.clear(); defences.clear(); home.clear(); fleet.clear(); focus_target = {}; dangers.clear(); visited.clear(); next_reinforcement = 0; pool_before = 0; jobs.clear(); job_report = 0;
            battle_line = battle_line_until = battle_line_reported = 0;
            controls_locked = false;
            next_look = 0;
        }
        const auto text = [](const auto& value) { return std::get_if<std::string>(&value.data); };
        for (const auto& command : tick.battle_presentation) {
            if (command.verb == eawr::script::foc::verb_lock_controls && !command.arguments.empty())
                if (const auto* flag = std::get_if<bool>(&command.arguments[0].data)) controls_locked = *flag;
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
        const auto tyber = [&](const tt::UnitState& unit) {
            const auto named = [&](const tt::TypeId type) {
                auto name = type_name(type);
                for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return name.find("tyber") != std::string::npos;
            };
            return named(unit.type_id) || (unit.purchase_type != 0 && named(unit.purchase_type))
                || std::any_of(unit.contained.begin(), unit.contained.end(), [&](const auto& rider) { return named(rider.type_id); });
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
            if (craft.contains(unit.entity_id)) continue;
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
        // Tyber Zann's ship leads (an armed one before a shuttle); every ship that carries him is kept alive.
        const tt::UnitState* lead{};
        for (const auto* unit : ours) if (tyber(*unit) && (!lead || (armed(*unit) && !armed(*lead)))) lead = unit;
        for (const auto* unit : ours) home.try_emplace(unit->entity_id, unit->position);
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
        const bool escorted = std::any_of(ours.begin(), ours.end(), [&](const auto* unit) { return !tyber(*unit) && armed(*unit); });
        // Armed enemy objects that do not move (defence satellites, stations), as the player has seen them.
        for (const auto* enemy : theirs)
            if (armed(*enemy) && !battle->motion().find(enemy->type_id) && !flight_lead.contains(enemy->entity_id)) defences[enemy->entity_id] = enemy->position;
        std::erase_if(defences, [&](const auto& row) { return !battle->unit_state(row.first); });
        const auto near_defence = [&](const eawr::sim::math::Vec3& point) {
            return std::any_of(defences.begin(), defences.end(), [&](const auto& row) { return distance(row.second, point) < 2500.0; })
                || std::any_of(dangers.begin(), dangers.end(), [&](const auto& spot) { return distance(spot, point) < 2500.0; });
        };
        const auto& from = (lead ? *lead : *ours.front()).position;
        const auto nearest_enemy = [&](const eawr::sim::math::Vec3& point) {
            const tt::UnitState* best{};
            for (const auto* enemy : theirs) if (!best || distance(enemy->position, point) < distance(best->position, point)) best = enemy;
            return best;
        };
        const auto hostile_object = [&](const eawr::sim::EntityId id) -> const tt::UnitState* {
            for (const auto& unit : units) if (unit.entity_id == id && hostile(unit.owner)) return &unit;
            return nullptr;
        };
        // The goal: the nearest blip, else the nearest enemy in view (the escort's), else the nearest point of the sweep not yet
        // reached and clear of the defences seen.
        std::optional<eawr::sim::math::Vec3> goal;
        eawr::sim::EntityId goal_object{};
        std::string goal_name;
        for (const auto& [name, blip] : blips) {
            auto at = blip.position;
            if (blip.unit) { const auto live = battle->unit_state(blip.object); if (!live) continue; at = live->position; }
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
            if (sweep.empty()) sweep = sweep_points(*battle, from);
            std::erase_if(sweep, [&](const auto& point) { return distance(point, from) < 600.0 || near_defence(point); });
            const auto next = std::min_element(sweep.begin(), sweep.end(), [&](const auto& a, const auto& b) { return distance(a, from) < distance(b, from); });
            if (next != sweep.end()) { goal = *next; goal_name = "the sweep"; }
        }
        if (!goal) return;
        // A blip on an armed enemy is a target; a blip on anything else (a pick-up, a wreck the enemy owns) is a place to fly to.
        const auto* target = goal_object ? hostile_object(goal_object) : nullptr;
        if (target && !armed(*target)) target = nullptr;
        const bool pick_up = (goal_name.starts_with("blip")) && !target;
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
                    auto name = type_name(enemy->type_id);
                    for (auto& c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    if (std::find(priorities.begin(), priorities.end(), name) != priorities.end()) focus = enemy;
                }
                if (!focus) for (const auto* enemy : theirs) if (enemy->entity_id == focus_target) focus = enemy;
                if (!focus) focus = nearest_enemy(centre);
                if (focus && distance(focus->position, centre) > 6000.0) focus = nullptr;
                focus_target = focus ? focus->entity_id : eawr::sim::EntityId{};
            }
        }
        reinforce(*battle, *conflict, me, lead ? home[lead->entity_id] : from);
        // While a unit is on an errand the escort clears the way to where it is going.
        const tt::UnitState* errand_target{};
        for (const auto* unit : ours)
            for (const auto& [carrier, destination] : errands)
                if (upper(type_name(unit->type_id)) == carrier)
                    for (const auto& other : units) if (upper(type_name(other.type_id)) == destination) errand_target = &other;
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
            const auto errand = std::find_if(errands.begin(), errands.end(), [&](const auto& row) { return upper(type_name(unit->type_id)) == row.first; });
            if (errand != errands.end()) {
                const auto there = std::find_if(units.begin(), units.end(), [&](const auto& other) { return upper(type_name(other.type_id)) == errand->second; });
                if (there != units.end()) {
                    const tt::UnitState* guard{};
                    for (const auto* other : ours)
                        if (other != unit && !tyber(*other) && armed(*other) && (!guard || distance(other->position, there->position) < distance(guard->position, there->position)))
                            guard = other;
                    // It waits where it started until no armed enemy but the destination itself is near the destination.
                    const bool clear = std::none_of(theirs.begin(), theirs.end(), [&](const auto* enemy) {
                        return enemy->entity_id != there->entity_id && armed(*enemy) && distance(enemy->position, there->position) < 3000.0;
                    });
                    if (guard && !clear) give(*conflict, me, *unit, "waits for the way to " + type_name(there->type_id), tt::MovePayload{home.at(unit->entity_id)});
                    else give(*conflict, me, *unit, "flies to " + type_name(there->type_id), tt::MovePayload{there->position});
                    continue;
                }
            }
            if (tyber(*unit)) {
                // Tyber has to live. Alone, he attacks only the target the mission marks, keeps clear of armed enemies that close
                // in (unless a pick-up is right there) and otherwise goes about the pick-ups and the search. With an escort, he
                // fights beside it while in good shape and pulls back to where he started when hurt.
                if (!escorted) {
                    if (target && armed(*unit)) { give(*conflict, me, *unit, "attacks " + goal_name, tt::AttackPayload{target->entity_id}); continue; }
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
                if (!armed(*unit) || health(*unit) < 0.5) {
                    if (pick_up && unit == lead) give(*conflict, me, *unit, "flies to " + goal_name, tt::MovePayload{*goal});
                    else give(*conflict, me, *unit, "pulls back", tt::MovePayload{home.at(unit->entity_id)});
                    continue;
                }
                if (pick_up && unit == lead) { give(*conflict, me, *unit, "flies to " + goal_name, tt::MovePayload{*goal}); continue; }
            }
            if (errand_target && (!focus || distance(focus->position, unit->position) > 1500.0)) {
                give(*conflict, me, *unit, "pushes towards " + type_name(errand_target->type_id), tt::AttackMovePayload{errand_target->position, {}});
                continue;
            }
            if (focus) {
                give(*conflict, me, *unit, "attacks " + type_name(focus->type_id) + " #" + std::to_string(focus->entity_id), tt::AttackPayload{focus->entity_id});
                continue;
            }
            if (const auto* enemy = nearest_enemy(unit->position); enemy && distance(enemy->position, unit->position) < 2500.0) {
                give(*conflict, me, *unit, "attacks " + type_name(enemy->type_id) + " #" + std::to_string(enemy->entity_id), tt::AttackPayload{enemy->entity_id});
                continue;
            }
            if (target) give(*conflict, me, *unit, "attacks " + goal_name, tt::AttackPayload{target->entity_id});
            else if (lead && unit != lead) give(*conflict, me, *unit, "escorts Tyber Zann", tt::GuardPayload{{}, lead->entity_id});
            else give(*conflict, me, *unit, "attack-moves to " + goal_name, tt::AttackMovePayload{*goal, {}});
        }
    }
    // Ships waiting in the reinforcement pool come in, one a second, at the first free point found around `near`.
    void reinforce(const tt::TacticalSession& battle, const cp::ConflictRecord& conflict, const tt::PlayerId me, const eawr::sim::math::Vec3& near) {
        const auto ledgers = battle.ledgers();
        const auto ledger = std::find_if(ledgers.begin(), ledgers.end(), [&](const auto& row) { return row.player == me; });
        if (ledger == ledgers.end() || ledger->pool.empty() || battle.completed_tick() < next_reinforcement) return;
        // A ship that did not come in (no room under the population cap yet) is asked for again ten seconds later.
        if (pool_before != 0 && ledger->pool.size() >= pool_before) next_reinforcement = battle.completed_tick() + 300;
        pool_before = ledger->pool.size();
        if (battle.completed_tick() < next_reinforcement) return;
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
    [[nodiscard]] bool reached(std::string_view name) const { return game.story_engine()->triggered(plot_name, name); }
    void step() {
        if (const auto& lines = game.story_engine()->speech().lines; !lines.empty()) submit(gc::StorySpeechDone{lines.front().line});
        // WST-121: a story battle's own lines, each heard for about three seconds (no audio here to time them).
        if (const auto* speech = game.battle_story_speech(); speech && !speech->lines.empty() && game.conflict()) {
            const auto& front = speech->lines.front();
            if (front.line != battle_line) { battle_line = front.line; battle_line_until = game.completed_tick() + 90; }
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
        for (const auto& row : tick.diagnostics)
            if (row.severity == eawr::core::Severity::error && std::find(problems.begin(), problems.end(), row.message) == problems.end())
                problems.push_back(row.message);
        const auto battle_tick = [&] { return "tick " + std::to_string(game.battle() ? game.battle()->completed_tick() : 0) + ": "; };
        for (const auto& row : tick.battle_scripts) { // a script error stops its thread: the mission would stall
            if (row.code == eawr::script::authoritative::codes::script_error && std::find(problems.begin(), problems.end(), row.message) == problems.end())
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
                refused.push_back("order at tick " + std::to_string(event.tick) + ": " + std::string(gc::to_string(event.reason))
                    + " subject=" + std::to_string(event.subject));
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
        for (const auto type : group) if (!send(type, planet_name)) return false;
        const auto first = holders(group.front());
        if (first.empty()) return false;
        const auto target = first.front().id;
        for (const auto type : group)
            for (const auto& holder : holders(type)) if (holder.id != target) submit(gc::MergeFleets{holder.id, target});
        return until([&] {
            return std::all_of(group.begin(), group.end(), [&](const auto type) {
                const auto at = holders(type);
                return at.size() == 1 && at.front().id == target;
            });
        }, 300, "the heroes share one fleet");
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
    // A corruption uses up the Saboteur, so each planet needs a new one: bought at Ryloth, then waited for.
    bool build_saboteur() {
        if (!afford(1500)) return false;
        submit(gc::ProductionCommand{planets.at("Ryloth"), types.at("Underworld_Saboteur_Team"), gc::ProductionAction::buy, gc::ProductionDomain::ground});
        return until([&] { return !holders("Underworld_Saboteur").empty(); }, 20000, "a Saboteur is built");
    }
    // Every holder of the player's objects of `type` goes to `to`: a fleet moves, a landed one launches in its own fleet.
    bool send(std::string_view type, std::string_view to_name) {
        const auto to = planets.at(std::string(to_name));
        const auto start = holders(type);
        expect(!start.empty(), std::string(type) + " is on the map");
        if (start.empty()) return false;
        const auto now = snapshot();
        std::map<gc::PlanetId, std::vector<eawr::sim::EntityId>> launches;
        for (const auto& holder : start) {
            if (holder.fleet && holder.planet == to) continue;
            if (holder.planet == to) { submit(gc::LaunchFromSurface{{holder.id}, 0, 0}); continue; } // on the surface there: up to orbit
            const auto path = view::destination_path(*now, player, holder.planet, to, input_planets(*now), true);
            expect(path.has_value(), std::string(type) + " has a route to " + std::string(to_name));
            if (!path) return false;
            if (holder.fleet) submit(gc::MoveFleet{holder.id, *path, std::nullopt, false, 0});
            else launches[holder.planet].push_back(holder.id);
        }
        for (const auto& [from, units] : launches) {
            const auto path = view::destination_path(*now, player, from, to, input_planets(*now), true);
            submit(gc::LaunchFleet{units, *path, std::nullopt, 0});
        }
        const auto count = std::count_if(start.begin(), start.end(), [](const auto&) { return true; });
        return until([&] {
            const auto at = holders(type);
            return !at.empty() && static_cast<std::ptrdiff_t>(at.size()) <= count
                && std::all_of(at.begin(), at.end(), [&](const auto& holder) { return holder.fleet && !holder.transit && holder.planet == to; });
        }, 20000, std::string(type) + " arrives at " + std::string(to_name));
    }
    // The Saboteur's corruption at the planet it orbits: the drop on the planet's own tile, the menu opened as the HUD reports
    // it, then the menu's order for the choice of `type`.
    bool corrupt(gc::corruption_fixture::Type type, std::string_view planet_name) {
        const auto planet = planets.at(std::string(planet_name));
        const auto where = place("Underworld_Saboteur");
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

// `tiny`: the space missions win by themselves (missions_overlay) and the walk goes on through Act I; otherwise the stock
// piracy mission runs for two minutes, or with `play` is played to its end, which must be a win that corrupts Mandalore.
// `bespin` (with `tiny`): after mission 7 the walk takes the optional Bespin piracy story mission and plays it until its first
// objective, the one the Interdictor's stored height decides (LZ-05), is complete.
void story_walk(bool tiny, bool play = false, bool bespin = false) {
    const Overlay folder{std::filesystem::current_path() / ("story-walk-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))};
    const Installed installed(tiny ? missions_overlay(folder) : base_mounts());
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
    for (const auto& location : plan.locations()) if (location.planet) walk.planets.emplace(location.original_type, location.planet->id);
    for (const auto& binding : plan.type_bindings()) walk.types.emplace(binding.original_type, binding.id);
    walk.market_items = must(cp::load_black_market_item_names(*installed.files));
    const auto report = [&] {
        for (const auto& line : walk.refused) std::cerr << "  refused: " << line << '\n';
        for (const auto& line : walk.battles) std::cerr << "  " << line << '\n';
    };
    using Type = gc::corruption_fixture::Type;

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
        return report();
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
        return report();
    }
    if (!walk.until([&] { return walk.result.has_value(); }, 3000, "the piracy mission ends")) return report();
    expect(walk.result->winner == walk.player, "the piracy mission is won");
    if (!walk.event("CORRUPT_MANDALORE_FOR_TUT") || !walk.event("UNDERWORLD_REVEAL_YAVIN", 40000)) return report();
    // Yavin: the Tyber's fleet enters and the mission's LINK_TACTICAL starts the story battle.
    if (!walk.send("Tyber_Zann_Passenger", "Yavin")) {
        if (!walk.game.battle()) return report();
    }
    if (!walk.until([&] { return walk.reached("UNDERWORLD_ACTI_M02_START") && walk.game.battle() != nullptr; }, 3000,
            "the Yavin mission's battle starts")) return report();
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
    if (const auto tyber = walk.holders("Tyber_Zann_Passenger"); tyber.empty()
        || !walk.gather({"Tyber_Zann_Passenger", "Urai_Fen"}, walk.planet_name(tyber.front().planet))) return report();
    if (!walk.send("Tyber_Zann_Passenger", "Dathomir")) return report();
    if (!walk.event("UNDERWORLD_ACTII_M06_START", 600)
        || !walk.event("UNDERWORLD_MISSION_SIX_COMPLETED", 600)) return report();
    // Mission 7: Tyber Zann lands on Bespin.
    if (!walk.event("UNDERWORLD_MISSION_07_REVEAL_BESPIN", 60000) || !walk.send("Tyber_Zann_Passenger", "Bespin_Story")) return report();
    if (const auto tyber = walk.holders("Tyber_Zann_Passenger"); !tyber.empty()) walk.submit(gc::LandFleet{tyber.front().id, walk.planets.at("Bespin_Story")});
    if (!walk.event("UNDERWORLD_ACTII_M07_START", 600) || !walk.event("UNDERWORLD_MISSION_07_COMPLETED", 600)) return report();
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
        // The mission is not played to its end: whether the scripted player then wins depends on combat balance, not on LZ-05.
        const auto first_objective = [&] {
            return std::any_of(walk.battle_log.begin(), walk.battle_log.end(), [](const auto& line) {
                return line.ends_with("plot OBJECTIVE_COMPLETE TEXT_BESPIN_PIRACY_OBJECTIVE_01");
            });
        };
        walk.until(first_objective, 3 * 60 * 30, "the Bespin piracy mission's first objective completes (LZ-05)");
        expect(walk.problems.empty(), "the Bespin piracy story mission raises no error");
        std::cerr << "  Bespin piracy mission: " << walk.orders - orders << " orders, " << walk.battle_ticks - ticks << " battle ticks\n";
        for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
        for (const auto& line : walk.problems) std::cerr << "  Bespin piracy mission: " << line << '\n';
        return report();
    }
    // Mission 9 (space): Tyber Zann enters Carida.
    if (!walk.event("UNDERWORLD_MISSION_09_REVEAL_CARIDA", 60000) || !walk.send("Tyber_Zann_Passenger", "Carida")) return report();
    if (!walk.until([&] { return walk.reached("UNDERWORLD_ACTII_M09_START") && walk.game.battle() != nullptr; }, 3000,
            "the Carida mission's battle starts") || !walk.event("UNDERWORLD_MISSION_09_COMPLETED", 3000)) return report();
    // The old Tyber Zann is removed (REMOVE_UNIT, WST-119) and Tyber with the Peacebringer takes his place.
    if (!walk.event("SPAWN_NEW_TYBER_WITH_PEACEBRINGER", 3000)) return report();
    expect(walk.holders("Tyber_Zann_Passenger").empty() && !walk.holders("Tyber_Zann").empty(),
        "WST-40/119: the old Tyber Zann is removed with his transport; the new one is on the map");

    // Act III. Mission 11: Tyber Zann, Urai Fen and Silri, alone in one fleet, enter Coruscant.
    if (!walk.event("UNDERWORLD_A03M11_INTRO_DIALOG_08B", 80000)) return report();
    if (const auto tyber = walk.holders("Tyber_Zann"); tyber.empty()
        || !walk.gather({"Tyber_Zann", "Urai_Fen", "Silri"}, walk.planet_name(tyber.front().planet))) return report();
    if (!walk.send("Tyber_Zann", "Coruscant") || !walk.event("UNDERWORLD_ACTII_M11_START", 600)
        || !walk.event("UNDERWORLD_MISSION_11_COMPLETED", 600)) return report();
    // Mission 12 (space): Tyber Zann enters Kuat; winning it wins the campaign.
    if (!walk.event("STORY_DIALOG_ACTIII_MISSION_12", 80000) || !walk.send("Tyber_Zann", "Kuat")) return report();
    if (!walk.until([&] { return walk.reached("UNDERWORLD_ACTII_M12_START") && walk.game.battle() != nullptr; }, 3000,
            "the Kuat mission's battle starts") || !walk.event("UNDERWORLD_MISSION_12_COMPLETED", 3000)
        || !walk.event("UNDERWORLD_WINS_THE_GAME", 600)) return report();
    report();
}

// A stock space mission played for two minutes with its own plot and script: Tyber Zann's company starts at the mission's
// planet (the overlay) and goes up into orbit, and the campaign's main plot is replaced by the mission's LINK_TACTICAL with
// the parameters the installed plot gives its start event.
// `story_types`: types the mission's battle must be able to create although no roster or map brings them: one only the
// mission's own script names, and one no script names at all, as a name a script builds at run time (WST-45).
struct MissionCase {
    std::string_view label, start_event, planet, team; std::vector<std::string_view> escort{}; std::vector<std::string_view> story_types{};
};
// `play`: played to its end, which must be a win; otherwise two minutes, which must raise no error.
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
        write_text(folder.directory / "xml" / "story_campaign_underworld.xml", "<?xml version=\"1.0\" ?>\n<Story>\n"
            + event("Test_Start_Mission", "STORY_ELAPSED", {"1"}, "LINK_TACTICAL", params) + "</Story>\n");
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
    walk.submit(gc::LaunchFromSurface{{tyber}, 0, 0});
    const std::string label(mission.label);
    walk.until([&] { return walk.game.battle() != nullptr; }, 3000, label + ": the mission's battle starts");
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
    if (!play) {
        walk.until([&] { return walk.result.has_value() || walk.battle_ticks > 3600; }, 5000, label + ": two minutes of the mission");
        expect(std::find(walk.presented.begin(), walk.presented.end(), "ADD_OBJECTIVE") != walk.presented.end(),
            label + ": the mission's objectives appear");
        expect(walk.problems.empty(), label + ": two minutes of the mission raise no error");
        for (const auto& line : walk.problems) std::cerr << "  " << label << ": " << line << '\n';
        return;
    }
    if (!walk.until([&] { return walk.result.has_value(); }, minutes * 60 * 30, label + ": the mission ends"))
        if (const auto* battle = walk.game.battle()) { // what is still on the field when the mission does not end
            std::map<std::string, int> left;
            for (const auto& unit : battle->units())
                if (unit.owner != 0) ++left["player " + std::to_string(unit.owner) + " " + walk.type_name(unit.type_id)];
            for (const auto& [what, count] : left) std::cerr << "  still there: " << count << " x " << what << '\n';
        }
    expect(std::find(walk.presented.begin(), walk.presented.end(), "ADD_OBJECTIVE") != walk.presented.end(),
        label + ": the mission's objectives appear");
    expect(walk.result && walk.result->winner == underworld, label + ": the mission is won");
    expect(walk.problems.empty(), label + ": the mission raises no error");
    std::cerr << "  " << label << ": " << walk.orders << " orders, " << walk.battle_ticks << " battle ticks\n";
    for (const auto& line : walk.battle_log) std::cerr << "    " << line << '\n';
    for (const auto& line : walk.problems) std::cerr << "  " << label << ": " << line << '\n';
}
} // namespace

int main(int argc, char** argv) {
    try {
        const std::string only = argc > 1 ? argv[1] : "";
        if (only.empty() || only == "battle") { story_battle(true); story_battle(false); }
        if (only.empty() || only == "walk") story_walk(true);
        if (only == "mandalore") story_walk(false, true); // the first space battle, played to its end
        if (only == "bespin") story_walk(true, false, true); // the walk to mission 7, then Bespin piracy to its first objective
        if (only.empty()) story_walk(false);
        // Without arguments each stock mission runs two minutes. `missions` plays the three to their end, `m02`, `m09` or `m12`
        // one of them, each for at most 30 minutes or the given number.
        const int minutes = argc > 2 ? std::stoi(argv[2]) : 30;
        const bool play = !only.empty();
        const auto mission = [&](std::string_view key) { return only.empty() || only == "missions" || only == key; };
        if (mission("m02")) stock_mission({"Mission 2 (Yavin)", "Underworld_ActI_M02_Start", "Yavin", "Tyber_Zann_Team_No_Peacebringer",
            {}, {"UM01_MERCHANT_FREIGHTER", "Empire_Pirate_Frigate"}}, minutes, play);
        if (mission("m09")) stock_mission({"Mission 9 (Carida)", "Underworld_ActII_M09_Start", "Carida", "Tyber_Zann_Team_No_Peacebringer",
            {"Vengeance_Frigate", "Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship", "Crusader_Gunship", "Crusader_Gunship",
                "Crusader_Gunship", "Interceptor4_Frigate", "Interceptor4_Frigate", "Interceptor4_Frigate"}}, minutes, play);
        if (mission("m12")) stock_mission({"Mission 12 (Kuat)", "Underworld_ActII_M12_Start", "Kuat", "Tyber_Zann_Team",
            {"Kedalbe_Battleship", "Vengeance_Frigate", "Vengeance_Frigate", "Crusader_Gunship", "Crusader_Gunship", "Interceptor4_Frigate",
                "Interceptor4_Frigate"}}, minutes, play);
    } catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
