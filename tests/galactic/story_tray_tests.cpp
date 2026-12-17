#include "../support/result.hpp"
#include "galactic_support.hpp"
#include "galactic/command_press.hpp"
#include "galactic/tray_script_state.hpp"
#include "eawr/campaign/galactic_story_scripts.hpp"
#include "eawr/campaign/game_session.hpp"
#include "eawr/checkpoint/game.hpp"
#include "eawr/platform/campaign_service_configuration.hpp"
#include "eawr/platform/live_game_lockstep.hpp"
#include "eawr/platform/live_game_session.hpp"
#include "eawr/platform/sim_workers.hpp"
#include "eawr/script/authoritative/scheduler.hpp"
#include "eawr/script/authoritative/tray_api.hpp"
#include "eawr/sim/galactic/story_engine.hpp"
#include "eawr/sim/world.hpp"
#include "eawr/vfs/vfs.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

// docs/ui/tray-lua-api.md: EawrTray end to end on a real game session, plot engine and story scripts. The filter script
// is the sample of that document. Two seats of one player (co-op) and two "peers" (two sessions fed the same orders),
// each with its own screen state. All names are made up.
namespace {
namespace st = eawr::sim::galactic::story;
namespace gc = eawr::sim::galactic;
namespace auth = eawr::script::authoritative;
namespace cpn = eawr::campaign;
namespace cp = eawr::checkpoint;
namespace vg = eawr::viewer::galactic;
using eawr::testing::take;
using galactic_test::expect;
using Names = std::set<std::string>;

void write(const std::filesystem::path& path, const std::string& body) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << body;
}

constexpr std::string_view unit_table = R"LUA(
return { {name="Unit_Cap", cat="Capital"}, {name="Unit_Fri", cat="Frigate"}, {name="Unit_Fig", cat="Fighter"} }
)LUA";

// The document's sample, unchanged.
constexpr std::string_view sample = R"LUA(
units   = require("MyUnitTable")
buttons = { b_my_capitals = "Capital", b_my_frigates = "Frigate" }
chosen  = {}

function Show_Filter(player, seat)
  local hide, cat = {}, chosen[seat]
  if cat then
    for _, u in pairs(units) do if u.cat ~= cat then table.insert(hide, u.name) end end
  end
  EawrTray.Hide_Types(player, hide, seat)
  for button, c in pairs(buttons) do EawrTray.Set_Selected(player, button, c == cat, seat) end
end

function EawrTray_On_Click(component, player, seat)
  local cat = buttons[component]
  if not cat then return end
  if chosen[seat] == cat then chosen[seat] = nil else chosen[seat] = cat end
  Show_Filter(player, seat)
end

function EawrTray_On_Refresh(player, seat) Show_Filter(player, seat) end
)LUA";

// Around the sample: counters, a hide-everything button and a button that tries every bad argument.
constexpr std::string_view probe = R"LUA(
Clicks = 0
Refreshes = 0
Survived = 0
Returned = 0
Sample_Click = EawrTray_On_Click
Sample_Refresh = EawrTray_On_Refresh

function Contract(player)
  EawrTray.Hide_Types(nil, {"Unit_Cap"})
  EawrTray.Hide_Types(player, "Unit_Cap")
  EawrTray.Hide_Types(player, {a = "Unit_Cap"})
  EawrTray.Hide_Types(player, {"Unit_Cap"}, "one")
  EawrTray.Hide_Types(player, {"Unit_Cap"}, 1.5)
  EawrTray.Hide_Types(player)
  EawrTray.Set_Selected(player, 5, true)
  EawrTray.Set_Selected(player, "b_my_capitals", "yes")
  EawrTray.Set_Selected(player, function() end, true)
  EawrTray.Set_Selected()
  EawrTray.Hide_Types(player, {"No_Such_Unit", "unit_cap"})
  local back = EawrTray.Hide_Types(player, {Find_Object_Type("Unit_Fig"), 7}, 1)
  if back ~= nil then Returned = 1 end
  Survived = Survived + 1
end

function EawrTray_On_Click(component, player, seat)
  Clicks = Clicks + 1
  if component == "b_none" then
    EawrTray.Hide_Types(player, {"Unit_Cap", "Unit_Fri", "Unit_Fig"}, seat)
  elseif component == "b_contract" then
    Contract(player)
  else
    Sample_Click(component, player, seat)
  end
end

function EawrTray_On_Refresh(player, seat)
  Refreshes = Refreshes + 1
  Sample_Refresh(player, seat)
end

function main()
  while true do coroutine.yield(true) end
end
)LUA";

// Another player's script: it must hear nothing of player 1.
constexpr std::string_view other = R"LUA(
Clicks = 0
function EawrTray_On_Click() Clicks = Clicks + 1 end
function EawrTray_On_Refresh() Clicks = Clicks + 1 end
function main()
  while true do coroutine.yield(true) end
end
)LUA";

st::EventDef click_event(const std::string& name, const std::string& control) {
    st::EventDef e;
    e.name = name; e.type = "STORY_CLICK_GUI"; e.perpetual = true;
    e.params[0] = {control};
    return e;
}

// As a mod's filter plot does: a filter click also presses a tab (FORCE_CLICK_GUI).
st::EventDef tab_after_filter() {
    st::EventDef e;
    e.name = "FORCE_TAB"; e.type = "STORY_TRIGGER"; e.perpetual = true;
    e.prereqs = {{"CLICK_CAP"}, {"CLICK_FRI"}};
    e.reward_type = "FORCE_CLICK_GUI"; e.reward_params[0] = {"b_my_tab"};
    return e;
}

std::vector<st::SubPlotDef> plots() {
    st::SubPlotDef own;
    own.name = "Tray.xml"; own.script = "Tray_Script"; own.owner = 1;
    own.events = {click_event("CLICK_CAP", "b_my_capitals"), click_event("CLICK_FRI", "b_my_frigates"),
        click_event("CLICK_NONE", "b_none"), click_event("CLICK_CONTRACT", "b_contract"), tab_after_filter()};
    st::SubPlotDef theirs;
    theirs.name = "Theirs.xml"; theirs.script = "Other_Script"; theirs.owner = 2;
    theirs.events = {click_event("CLICK_THEIRS", "b_theirs")};
    return {own, theirs};
}

struct World {
    gc::GalacticSetup setup;
    std::vector<st::SubPlotDef> subs{plots()};
    std::shared_ptr<const cpn::GalacticStoryScripts> content;
    st::Config config;
    cpn::GalacticStoryPlayers players;
    auth::SessionConfig scheduler;

    // `setters` false: the same scripts with every EawrTray setter call replaced by nothing. `knows_fighter` false: the
    // story host does not know that type name, so Hide_Types publishes a shorter list.
    World(const std::filesystem::path& folder, const std::string& layer, const bool setters = true, const bool knows_fighter = true) {
        gc::SyntheticGalaxyOptions shape;
        shape.players = 2; shape.planets = 4; shape.coop_seat = true; // seats 1 and 3 both play player 1
        setup = gc::synthetic_galaxy(shape);
        std::filesystem::remove_all(folder);
        write(folder / "loose" / "scripts" / "library" / "MyUnitTable.lua", std::string(unit_table));
        std::string script = std::string(sample) + std::string(probe);
        if (!setters) {
            for (const auto call : {std::string_view("EawrTray.Hide_Types("), std::string_view("EawrTray.Set_Selected(")})
                for (auto at = script.find(call); at != std::string::npos; at = script.find(call, at))
                    script.replace(at, call.size(), "Skip(");
            script = "local functions = EawrTray\nfunction Skip() end\n" + script;
        }
        write(folder / "loose" / "scripts" / "story" / "Tray_Script.lua", script);
        write(folder / "loose" / "scripts" / "story" / "Other_Script.lua", std::string(other));
        eawr::vfs::MountSpec mount;
        mount.layer_id = layer;
        mount.data_root = folder / "loose";
        const auto files = take(eawr::vfs::Vfs::mount(std::vector<eawr::vfs::MountSpec>{mount}));
        content = take(cpn::GalacticStoryScripts::load(files, subs));
        config.factions = {{"ALPHA", 1}, {"BETA", 2}};
        players.factions = {"Alpha", "Beta"};
        players.players = {{1, "Alpha"}, {2, "Beta"}};
        players.types = {{"Unit_Cap", 1000}, {"Unit_Fri", 1001}};
        if (knows_fighter) players.types.push_back({"Unit_Fig", 1002});
        scheduler.seed = setup.seed;
        scheduler.galactic_clock = true;
        scheduler.tick_duration = {1, 30};
    }

    [[nodiscard]] std::vector<st::PlotRecord> records() const { return {{1, "plot.xml"}, {2, "plot2.xml"}}; }
};

// One computer of the match.
struct Peer {
    const World& world;
    std::shared_ptr<cpn::GalacticStoryLink> link{std::make_shared<cpn::GalacticStoryLink>()};
    cpn::GameSession game;
    std::map<std::uint32_t, std::uint64_t> sequence;
    std::map<std::uint32_t, vg::TrayScriptState> screens; // by seat; each applies what is meant for it
    std::vector<std::string> requests;                    // every tray request this peer published
    std::vector<std::string> trail;                       // the state digest after every step

    explicit Peer(const World& value) : world(value), game(take(cpn::GameSession::create(value.setup))) {
        auto ai = take(auth::ScriptScheduler::create(world.scheduler, {}));
        auto story = take(cpn::create_galactic_story_scheduler(*world.content, world.scheduler, false, world.players, {}, {}, link));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(story, *world.content, notes));
        expect(notes.empty(), "the tray scripts start");
        take(game.install_story(world.config, world.records(), world.subs));
        take(game.install_galactic_scripts(std::move(ai), std::move(story)));
        game.bind_story_scripts(world.content);
        take(game.connect_story_link(link));
    }
    // A loaded game: fresh screens, as after a restart.
    Peer(const World& value, std::shared_ptr<cpn::GalacticStoryLink> restored_link, cpn::GameSession&& restored)
        : world(value), link(std::move(restored_link)), game(std::move(restored)) {}

    void submit(const std::uint32_t seat, gc::CommandPayload payload) {
        take(game.submit(gc::GameCommand{{game.completed_tick(), {seat}, ++sequence[seat]}, std::move(payload)}));
    }
    void step(const eawr::sim::PartitionExecutor& executor) {
        const auto tick = take(game.step(executor));
        for (const auto& row : tick.story_presentation) {
            const auto* request = std::get_if<st::ConsumerRequest>(&row.payload);
            if (!request || request->consumer != st::Consumer::tray) continue;
            std::string line = std::to_string(row.owner) + " " + request->reward_name;
            for (const auto& parameter : request->parameters) line += " " + parameter;
            requests.push_back(std::move(line));
            if (row.owner != 1) continue;
            for (const std::uint32_t seat : {1U, 3U}) screens[seat].apply(*request, seat);
        }
        trail.push_back(game.state_sha256());
    }
    void settle(const eawr::sim::PartitionExecutor& executor, const int steps) {
        for (int i = 0; i < steps; ++i) step(executor);
    }
    [[nodiscard]] std::int64_t global(const std::string_view subplot, const std::string_view name) {
        const auto instance = world.content->find(subplot)->instance;
        const auto value = take(game.galactic_scripts()->story_scheduler().read_global(instance, name));
        const auto* number = value ? std::get_if<eawr::script::numeric::LuaNumber>(&value->data) : nullptr;
        return number ? static_cast<std::int64_t>(static_cast<std::int32_t>(*number)) : -1;
    }
    [[nodiscard]] bool lit(const std::uint32_t seat, const std::string& control) {
        const auto& selected = screens[seat].selected();
        const auto at = selected.find(vg::TrayScriptState::upper(control));
        return at != selected.end() && at->second;
    }
};

// How a save of a tray game is opened again, with a story link of its own.
cp::GameLoadOptions load_options(const World& world, const std::shared_ptr<cpn::GalacticStoryLink>& link) {
    cp::GameLoadOptions load;
    load.script_requirement = cpn::ScriptRequirement::none;
    load.configure_session = [&world](cpn::GameSession& fresh) {
        auto installed = fresh.install_story(world.config, world.records(), world.subs);
        if (installed) fresh.bind_story_scripts(world.content);
        return installed;
    };
    load.galactic_scripts = [&world, link] {
        using Result = eawr::core::Result<cp::GameLoadOptions::GalacticSchedulers>;
        auto ai = take(auth::ScriptScheduler::create(world.scheduler, {}));
        auto story = take(cpn::create_galactic_story_scheduler(*world.content, world.scheduler, false, world.players, {}, {}, link));
        return Result::success({std::move(ai), std::move(story)});
    };
    load.configure_native_ai = [link](cpn::GameSession& fresh) { return fresh.connect_story_link(link); };
    return load;
}

struct Outcome {
    std::vector<std::string> trail;
    std::vector<std::string> requests;
};

Outcome flow(const std::size_t workers, const std::filesystem::path& root) {
    const auto name = "tray-" + std::to_string(workers);
    World world(root / name, name);
    expect(world.content->uses_tray() && world.content->uses_tray_click() && world.content->uses_tray_refresh(),
        "the content names EawrTray and both callbacks");
    const eawr::platform::ThreadWorkerAdapter executor(workers);
    Peer a(world), b(world);
    expect(a.game.wants_tray_refresh(), "a screen of this game sends the refresh order");
    a.settle(executor, 4);
    b.settle(executor, 4);

    const auto both = [&](const std::uint32_t seat, const gc::CommandPayload& payload) {
        a.submit(seat, payload);
        b.submit(seat, payload);
        a.step(executor);
        b.step(executor);
        expect(a.trail.back() == b.trail.back(), "both peers hold the same state after the step");
    };

    // Two seats of one player choose different filters; each screen takes only its own, in the click's step.
    both(1, gc::GuiClick{"b_my_capitals"});
    expect(a.screens[1].hidden() == Names({"UNIT_FIG", "UNIT_FRI"}), "seat 1 sees only capitals after one step");
    expect(a.lit(1, "b_my_capitals") && !a.lit(1, "b_my_frigates"), "seat 1's button is lit");
    expect(a.screens[3].hidden().empty() && a.screens[3].selected().empty(), "the co-op partner's screen is untouched");
    both(3, gc::GuiClick{"b_my_frigates"});
    expect(a.screens[3].hidden() == Names({"UNIT_CAP", "UNIT_FIG"}) && a.lit(3, "b_my_frigates"), "seat 3 sees only frigates");
    expect(a.screens[1].hidden() == Names({"UNIT_FIG", "UNIT_FRI"}), "seat 1 keeps its own filter");
    expect(a.global("Tray.xml", "Clicks") == 2 && a.global("Theirs.xml", "Clicks") == 0,
        "the clicking player's script hears each click once, another player's script nothing");

    // Paused: one click, one step. The list narrows with no second order, no unpause and no galaxy time.
    both(1, gc::PauseGalaxy{});
    const auto frame = a.game.galaxy().clock().galactic_frame;
    both(1, gc::GuiClick{"b_my_frigates"});
    expect(a.screens[1].hidden() == Names({"UNIT_CAP", "UNIT_FIG"}) && a.lit(1, "b_my_frigates") && !a.lit(1, "b_my_capitals"),
        "a paused click narrows the list in its own step");
    expect(a.game.galaxy().clock().galactic_frame == frame && a.game.galaxy().clock().pause_depth != 0
            && b.game.galaxy().clock().galactic_frame == frame,
        "the galaxy stayed paused and no galaxy time passed");
    both(1, gc::GuiClick{"b_my_frigates"});
    expect(a.screens[1].hidden().empty() && !a.lit(1, "b_my_frigates"), "a second click clears the filter, still paused");
    both(1, gc::GuiClick{"b_none"});
    expect(a.screens[1].hidden() == Names({"UNIT_CAP", "UNIT_FIG", "UNIT_FRI"}), "a filter may hide everything");
    both(1, gc::GuiClick{"b_my_capitals"});

    // The binding contract: every bad call is a no-op and the script runs on.
    const auto published = a.requests.size();
    both(3, gc::GuiClick{"b_contract"});
    expect(a.global("Tray.xml", "Survived") == 1 && a.global("Tray.xml", "Returned") == 0,
        "no argument ends the script and the functions return nothing");
    expect(std::vector<std::string>(a.requests.begin() + static_cast<std::ptrdiff_t>(published), a.requests.end())
            == std::vector<std::string>({"1 EawrTray.Hide_Types 0 UNIT_CAP", "1 EawrTray.Hide_Types 1 UNIT_FIG"}),
        "only the two usable calls reach a screen: an unknown name and a number entry are left out");

    // The refresh order calls the seat's player scripts, which apply the saved choice again.
    both(1, gc::GuiClick{"b_my_capitals"}); // seat 1 chose Capital before the contract button: this clears it
    both(1, gc::GuiClick{"b_my_capitals"});
    a.screens.clear();
    both(1, gc::TrayRefresh{});
    expect(a.global("Tray.xml", "Refreshes") == 1 && a.global("Theirs.xml", "Clicks") == 0, "one refresh, to the owner's script");
    expect(a.screens[1].hidden() == Names({"UNIT_FIG", "UNIT_FRI"}) && a.lit(1, "b_my_capitals"), "the refresh restores seat 1");

    // Save paused with a filter, load: both peers write the same save, and the refresh order brings the list and the lit
    // button back on a new screen with the galaxy still paused.
    const auto identities = cp::game_identities(world.setup);
    const auto saved = take(cp::save_game_checkpoint(a.game, identities));
    expect(saved == take(cp::save_game_checkpoint(b.game, identities)), "both peers write the same save");
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    auto restored = take(cp::load_game_checkpoint(saved, identities, load_options(world, link), executor));
    Peer loaded(world, link, std::move(restored.session));
    loaded.sequence = a.sequence;
    expect(loaded.game.wants_tray_refresh() && loaded.game.galaxy().clock().pause_depth != 0, "the save loads paused");
    loaded.submit(1, gc::TrayRefresh{});
    loaded.step(executor);
    expect(loaded.screens[1].hidden() == Names({"UNIT_FIG", "UNIT_FRI"}) && loaded.lit(1, "b_my_capitals"),
        "load: the list and the lit button come back with one refresh order");
    expect(loaded.game.galaxy().clock().galactic_frame == frame, "and no galaxy time passed");
    a.submit(1, gc::TrayRefresh{});
    a.step(executor);
    expect(loaded.trail.back() == a.trail.back(), "the loaded game equals the one that kept running");

    return {a.trail, a.requests};
}

// A host without a build tray: the two functions do nothing and say so once. A content that never names EawrTray gets
// no binding at all.
void other_hosts() {
    auth::SessionConfig config;
    auth::ModuleManifest manifest;
    take(manifest.add("data/scripts/story/caller.lua",
        "Done = 0\nfunction Go() EawrTray.Hide_Types(1, {2}) EawrTray.Hide_Types(function() end) "
        "EawrTray.Set_Selected() Done = 1 end\n"));
    auto scripts = take(auth::ScriptScheduler::create(config, std::move(manifest)));
    take(scripts.create_instance(1, "data/scripts/story/caller.lua"));
    auth::ScriptEvent event;
    event.key = {scripts.completed_tick() + 1, auth::first_simulation_producer, 1, 0};
    event.target = 1;
    event.kind = auth::ScriptEvent::Kind::call;
    event.name = "Go";
    take(scripts.submit_event(std::move(event)));
    const eawr::sim::InlineExecutor executor;
    const auto report = take(scripts.service(executor));
    const auto done = take(scripts.read_global(1, "Done"));
    const auto* number = done ? std::get_if<eawr::script::numeric::LuaNumber>(&done->data) : nullptr;
    expect(number && static_cast<std::int32_t>(*number) == 1, "another host: the script runs past every call");
    const auto warnings = std::count_if(report.diagnostics.begin(), report.diagnostics.end(),
        [](const auto& row) { return row.code == auth::codes::script_warning; });
    expect(warnings == 2 && report.presentation.empty() && report.commands.empty(),
        "one warning per function, nothing staged");

    auth::ModuleManifest plain;
    take(plain.add("data/scripts/story/plain.lua", "function EawrTray_On_Click() end\n"));
    auto stock = take(auth::ScriptScheduler::create(config, std::move(plain)));
    expect(!stock.replace_stub_binding(auth::tray_hide_binding,
               [](auth::BindingContext&, const auth::ValueList&) { return eawr::core::Result<auth::ValueList>::success({}); }),
        "a content that never names the EawrTray table keeps its binding list");
}

// What a script hides or lights reaches no state. The same orders with the setter calls removed leave the same galaxy; a
// story host that knows one type name less publishes other lists and still has the same digests and the same save bytes.
void unaffected(const std::filesystem::path& root) {
    const eawr::platform::ThreadWorkerAdapter executor(1);
    const std::vector<std::pair<std::uint32_t, gc::CommandPayload>> orders{{1, gc::GuiClick{"b_my_capitals"}},
        {3, gc::GuiClick{"b_my_frigates"}}, {1, gc::PauseGalaxy{}}, {1, gc::GuiClick{"b_my_frigates"}},
        {1, gc::GuiClick{"b_none"}}, {1, gc::TrayRefresh{}}, {1, gc::ResumeGalaxy{}}, {1, gc::GuiClick{"b_my_capitals"}}};
    const World full(root / "unaffected", "unaffected");
    const World shorter(root / "unaffected", "unaffected", true, false);
    const World silent(root / "silent", "silent", false);
    Peer a(full), b(shorter), c(silent);
    for (auto* peer : {&a, &b, &c}) peer->settle(executor, 4);
    for (const auto& [seat, payload] : orders) {
        for (auto* peer : {&a, &b, &c}) {
            peer->submit(seat, payload);
            peer->step(executor);
        }
        expect(a.trail.back() == b.trail.back(), "another hidden list: the same state digest");
        expect(a.game.galaxy().state_sha256() == c.game.galaxy().state_sha256(), "setter calls removed: the same galaxy");
    }
    expect(!b.requests.empty() && a.requests != b.requests, "the two hosts did publish different lists");
    expect(!a.requests.empty() && c.requests.empty(), "the setter calls were removed");
    const auto identities = cp::game_identities(full.setup);
    expect(take(cp::save_game_checkpoint(a.game, identities)) == take(cp::save_game_checkpoint(b.game, identities)),
        "the save bytes do not depend on what is hidden");
}

// A lockstep driver reduced to what a rejoin or hot join does to the live session: it hands over a recovered game.
class Rejoin final : public eawr::platform::LiveGameStepDriver {
public:
    using Recovery = std::function<eawr::core::Result<eawr::platform::RecoveredGameOwner>(
        cpn::GameSession&, const eawr::sim::PartitionExecutor&)>;
    Recovery recovery;
    std::atomic<bool> recover{false};
    std::atomic<bool> adopted{false};

    eawr::core::Result<std::optional<cpn::GameTick>> step(eawr::platform::LiveGameStepContext& context,
        std::span<const eawr::platform::LiveGameOrder> orders, std::uint64_t) override {
        using Result = eawr::core::Result<std::optional<cpn::GameTick>>;
        waiting_.insert(waiting_.end(), orders.begin(), orders.end());
        if (!context.advance_allowed) return Result::success({});
        if (recover.exchange(false)) {
            auto owner = recovery(context.game, context.executor);
            if (!owner) return Result::failure(owner.error());
            if (auto done = context.adopt_recovered_owner(std::move(owner).value()); !done) return Result::failure(done.error());
            adopted = true;
            return Result::success({});
        }
        for (const auto& order : waiting_) {
            auto sent = context.game.submit(
                gc::GameCommand{{context.game.completed_tick(), order.seat, ++sequence_[order.seat.value]}, order.payload});
            if (!sent) return Result::failure(sent.error());
        }
        waiting_.clear();
        auto tick = context.game.step(context.executor);
        if (!tick) return Result::failure(tick.error());
        return Result::success(std::move(tick).value());
    }

private:
    std::vector<eawr::platform::LiveGameOrder> waiting_;
    std::map<std::uint32_t, std::uint64_t> sequence_;
};

// The live session hands a seat the story requests of its view player, so this galaxy has observers, as a campaign's
// does. Its fleets go: they would each need observer facts of their own.
void observe(World& world) {
    world.setup.fleets.clear();
    auto& seen = world.setup.observer.emplace();
    seen.human_observers = {1};
    for (const auto& player : world.setup.players) seen.players.push_back({player.player_id});
    for (const auto& planet : world.setup.planets) {
        gc::ObserverPlanet facts;
        facts.planet = planet.id;
        facts.current_owner = facts.current_controller = facts.allegiance = facts.target_owner = planet.owner;
        seen.planets.push_back(facts);
    }
    for (const auto& player : world.setup.players)
        for (const auto& planet : world.setup.planets) seen.records.push_back({player.player_id, planet.id});
}

// A live session's story and script services for the tray scripts.
std::shared_ptr<eawr::platform::CampaignServiceConfiguration> tray_services(
    const World& world, const std::shared_ptr<cpn::GalacticStoryLink>& link) {
    const auto services = std::make_shared<eawr::platform::CampaignServiceConfiguration>();
    services->configure_native_ai = [&world, link](cpn::GameSession& game) {
        auto ai = take(auth::ScriptScheduler::create(world.scheduler, {}));
        auto story = take(cpn::create_galactic_story_scheduler(*world.content, world.scheduler, false, world.players, {}, {}, link));
        std::vector<std::string> notes;
        take(cpn::start_galactic_story_scripts(story, *world.content, notes));
        take(game.install_story(world.config, world.records(), world.subs));
        take(game.install_galactic_scripts(std::move(ai), std::move(story)));
        game.bind_story_scripts(world.content);
        return game.connect_story_link(link);
    };
    return services;
}

// The HUD sends one TrayRefresh per value of tray_refresh_epoch(). A live session that adopts a recovered game offers a
// new value, and the refresh sent then brings the filter back from the script's saved choice.
void rejoin(const std::filesystem::path& root) {
    World world(root / "rejoin", "rejoin");
    observe(world);
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    const auto services = tray_services(world, link);
    const auto driver = std::make_shared<Rejoin>();
    driver->recovery = [&world, services](cpn::GameSession& running, const eawr::sim::PartitionExecutor& executor) {
        using Result = eawr::core::Result<eawr::platform::RecoveredGameOwner>;
        const auto identities = cp::game_identities(world.setup);
        const auto saved = take(cp::save_game_checkpoint(running, identities));
        const auto fresh_link = std::make_shared<cpn::GalacticStoryLink>();
        auto restored = take(cp::load_game_checkpoint(saved, identities, load_options(world, fresh_link), executor));
        auto session = std::make_shared<cpn::GameSession>(std::move(restored.session));
        const auto tick = session->completed_tick();
        return Result::success({std::move(session), services, tick});
    };
    eawr::platform::LiveGameSession::Options options;
    options.workers = 1;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    options.step_driver = driver;
    options.services = services;
    const auto live = take(eawr::platform::LiveGameSession::start(world.setup, std::move(options)));
    const auto reach = [&](const std::uint64_t tick) {
        live->advance_to(tick);
        expect(live->wait_for(tick, std::chrono::seconds(30)), "rejoin: the live game reaches tick " + std::to_string(tick));
    };
    reach(4);
    const auto first = live->tray_refresh_epoch();
    expect(first != 0, "a game with a refresh script offers a refresh");
    live->submit(eawr::platform::LiveGameOrder{{1}, gc::GuiClick{"b_my_capitals"}, {}});
    reach(7);
    expect(live->tray_refresh_epoch() == first, "ordinary ticks and clicks offer no second refresh");
    driver->recover = true;
    reach(10);
    const auto second = live->tray_refresh_epoch();
    expect(driver->adopted.load() && second != 0 && second != first, "an adopted game offers a new refresh");

    std::uint64_t cursor{};
    for (const auto& row : live->story_presentation_after(0, {1}).events) cursor = row.cursor;
    live->submit(eawr::platform::LiveGameOrder{{1}, gc::TrayRefresh{}, {}});
    reach(13);
    vg::TrayScriptState screen;
    for (const auto& row : live->story_presentation_after(cursor, {1}).events)
        if (const auto* request = std::get_if<st::ConsumerRequest>(&row.event.payload)) screen.apply(*request, 1);
    expect(screen.hidden() == Names({"UNIT_FIG", "UNIT_FRI"}), "the refresh after the rejoin brings the filter back");
    live->stop();
}

// Co-op (#10521) through the live session's own per-seat feed, as each HUD reads it: seats 1 and 3 play player 1, each
// filters for itself, also while the galaxy is paused. Returns every tick's state digest.
std::vector<std::string> live_coop(const std::size_t workers, const std::filesystem::path& root) {
    const auto name = "coop-" + std::to_string(workers);
    World world(root / name, name);
    observe(world);
    const auto link = std::make_shared<cpn::GalacticStoryLink>();
    eawr::platform::LiveGameSession::Options options;
    options.workers = workers;
    options.pacing = eawr::platform::LiveGameSession::Pacing::driven;
    options.services = tray_services(world, link);
    const auto live = take(eawr::platform::LiveGameSession::start(world.setup, std::move(options)));
    const auto order = [&](const std::uint32_t seat, gc::CommandPayload payload) {
        const auto tick = live->completed_tick();
        live->submit(eawr::platform::LiveGameOrder{{seat}, std::move(payload), {}});
        live->advance_to(tick + 1);
        expect(live->wait_for(tick + 1, std::chrono::seconds(30)), "co-op: the order's tick is reached");
    };
    // What the seat's HUD holds after reading its feed from the start.
    const auto screen = [&](const std::uint32_t seat) {
        vg::TrayScriptState state;
        for (const auto& row : live->story_presentation_after(0, {seat}).events)
            if (const auto* request = std::get_if<st::ConsumerRequest>(&row.event.payload)) state.apply(*request, seat);
        return state;
    };
    // The forced presses the seat's HUD would make.
    const auto presses = [&](const std::uint32_t seat) {
        std::size_t count{};
        for (const auto& row : live->story_presentation_after(0, {seat}).events)
            if (const auto* request = std::get_if<st::ConsumerRequest>(&row.event.payload);
                    request && request->reward_name == "FORCE_CLICK_GUI" && vg::forced_press_is_for(request->parameters, seat))
                ++count;
        return count;
    };
    const Names capitals{"UNIT_FIG", "UNIT_FRI"}, frigates{"UNIT_CAP", "UNIT_FIG"};
    live->advance_to(4);
    expect(live->wait_for(4, std::chrono::seconds(30)), "co-op: the live game starts");

    order(1, gc::GuiClick{"b_my_capitals"});
    expect(screen(1).hidden() == capitals, "co-op live: seat 1 sees only capitals");
    expect(screen(3).hidden().empty() && screen(3).selected().empty(), "co-op live: seat 3 is untouched");
    expect(presses(1) == 1 && presses(3) == 0, "co-op live: the press seat 1's click causes is seat 1's alone");
    order(3, gc::GuiClick{"b_my_frigates"});
    expect(screen(3).hidden() == frigates, "co-op live: seat 3 sees only frigates");
    expect(screen(1).hidden() == capitals, "co-op live: seat 1 keeps its own filter");
    expect(presses(1) == 1 && presses(3) == 1, "co-op live: seat 3's click presses seat 3's tab only");

    order(1, gc::PauseGalaxy{});
    const auto frame = live->frame({1}).latest->clock().galactic_frame;
    order(3, gc::GuiClick{"b_my_capitals"});
    expect(screen(3).hidden() == capitals, "co-op live: seat 3 filters while paused");
    expect(screen(1).hidden() == capitals, "co-op live: seat 1 is unchanged by it");
    order(1, gc::GuiClick{"b_my_capitals"});
    expect(screen(1).hidden().empty(), "co-op live: seat 1 clears its filter while paused");
    expect(screen(3).hidden() == capitals, "co-op live: seat 3 is unchanged by it");
    expect(live->frame({1}).latest->clock().galactic_frame == frame && live->frame({3}).latest->clock().pause_depth != 0,
        "co-op live: the galaxy stayed paused");
    const auto hashes = live->tick_hashes();
    live->stop();
    return hashes;
}

void tray(const std::filesystem::path& root) {
    other_hosts();
    unaffected(root);
    rejoin(root);
    expect(live_coop(1, root) == live_coop(4, root), "co-op live: every tick's digest is equal on 1 and 4 workers");
    Outcome reference;
    bool first = true;
    for (const auto workers : eawr::platform::determinism_worker_counts()) {
        const auto run = flow(workers, root);
        if (first) { reference = run; first = false; continue; }
        expect(run.trail == reference.trail, "every step's digest is equal on " + std::to_string(workers) + " workers");
        expect(run.requests == reference.requests, "the tray requests are equal on " + std::to_string(workers) + " workers");
    }
}
} // namespace

int case_galactic_story_tray_tests(int argc, char** argv) {
    try { tray(argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("story-tray")); }
    catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; }
    return galactic_test::failures ? 1 : 0;
}
