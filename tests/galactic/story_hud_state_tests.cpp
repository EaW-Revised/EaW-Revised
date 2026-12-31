#include "galactic/command_control_state.hpp"
#include "galactic/story_feed_pass.hpp"
#include "galactic/story_hud_state.hpp"
#include "galactic/story_click_gate.hpp"
#include "galactic/story_gui_properties.hpp"
#include "galactic/story_text_layout.hpp"
#include "galactic/story_text_state.hpp"
#include "galactic/tutorial_arrow_list.hpp"
#include "galactic/text_reveal.hpp"
#include "eawr/platform/live_story_feed.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #236 (G9/G10; WST-75): the local HUD state a story plot drives, without the engine's widgets. Synthetic component
// names only: nothing in the class knows a stock or mod control.
using namespace eawr::viewer::galactic;
namespace st = eawr::sim::galactic::story;

namespace {
st::ConsumerRequest flash(std::string name) { return {st::Consumer::gui, "FLASH_GUI", {std::move(name)}}; }
st::ConsumerRequest control(std::string reward, std::string value) { return {st::Consumer::control, std::move(reward), {std::move(value)}}; }
} // namespace

int case_galactic_story_hud_state_tests() {
    {
        // A child can be updated while its shell has not been constructed.
        // Its latest independent properties must be available when it appears.
        StoryGuiProperties properties;
        properties.record({st::Consumer::gui, "GUI_Component_Visibility", {"EarlyChild", "0"}});
        properties.record({st::Consumer::gui, "GUI_Component_Text", {"earlychild", "first"}});
        properties.record({st::Consumer::gui, "GUI_Component_Visibility", {"EARLYCHILD", "1"}});
        properties.record({st::Consumer::gui, "FORCE_CLICK_GUI", {"EarlyChild", "ignored"}});
        bool visible = false;
        std::string text;
        unsigned applied = 0;
        properties.for_each([&](const auto& request) {
            ++applied;
            if (request.reward_name == "GUI_Component_Visibility") visible = request.parameters[1] == "1";
            if (request.reward_name == "GUI_Component_Text") text = request.parameters[1];
        });
        assert(applied == 2 && visible && text == "first");
        properties = {};
        applied = 0;
        properties.for_each([&](const auto&) { ++applied; });
        assert(applied == 0); // a newly loaded timeline starts without the old presentation cache
    }
    {
        // SGC-19: what a save keeps of a selector. Its calls, run again on an empty screen, give the same state.
        StoryGuiProperties properties;
        properties.record({st::Consumer::gui, "GUI_Component_Text", {"Title", "TEXT_ERA"}});
        properties.record({st::Consumer::gui, "GUI_Component_Enable", {"Start", "0"}});
        properties.record_shell({st::Consumer::gui, "GUI_Component_Visibility", {"Main", "1"}});
        properties.record_shell({st::Consumer::gui, "GUI_Component_Visibility", {"Submenu", "1"}});
        properties.record_shell({st::Consumer::gui, "GUI_Component_Enable", {"SUBMENU", "0"}}); // hides
        properties.record_shell({st::Consumer::gui, "GUI_Component_Enable", {"submenu", "1"}}); // does not show again
        properties.record_shell({st::Consumer::gui, "GUI_Component_Enable", {"Plain", "1"}});   // only built
        const auto kept = properties.requests();
        assert(kept.size() == 5);
        assert(kept[0].parameters == (std::vector<std::string>{"Main", "1"}) && story_shell_visibility_effect(kept[0]) == true);
        assert(kept[1].parameters == (std::vector<std::string>{"Submenu", "0"}) && story_shell_visibility_effect(kept[1]) == false);
        assert(kept[2].parameters.front() == "Plain" && !story_shell_visibility_effect(kept[2]));
        StoryGuiProperties restored;
        for (std::size_t i = 0; i < kept.size(); ++i) i < 3 ? restored.record_shell(kept[i]) : restored.record(kept[i]);
        std::vector<std::uint8_t> bytes, again;
        encode_story_gui(bytes, {kept, {"Map_01"}});
        encode_story_gui(again, {restored.requests(), {"Map_01"}});
        assert(bytes == again);
        const auto decoded = decode_story_gui(bytes, 0);
        assert(decoded && *decoded == (StoryGuiState{kept, {"Map_01"}}));
        bytes.pop_back();
        assert(!decode_story_gui(bytes, 0));
        ControlStates controls;
        controls.add("Map_01", {}, true, false); controls.add("Map_02", {}, true, false); controls.add("Start", {}, false, false);
        for (const auto& name : decoded->selected) controls.set_selected(name, true);
        assert(controls.selected_names() == std::vector<std::string>{"Map_01"});
    }
    {
        // WGP-197 / GFC-40: independent authored rate, ordered wrapped lines,
        // wall-time progress, the display cap and UTF-16 units.
        eawr::data::XmlNode constants;
        assert(!text_reveal_rate(constants));
        eawr::data::XmlNode rate;
        rate.name = "Text_Reveal_Rate"; rate.raw_text = " 7.5 ";
        constants.children.push_back(rate);
        assert(text_reveal_rate(constants) == 7.5F);
        constants.children.front().raw_text = "nan";
        assert(!text_reveal_rate(constants));
        constants.children.front().raw_text = "0";
        assert(text_reveal_rate(constants) == 0.0F);
        constants.children.front().raw_text = "+19";
        assert(text_reveal_rate(constants) == 19.0F);
        constants.children.front().raw_text = "12junk";
        assert(!text_reveal_rate(constants));
        TextReveal reveal;
        const std::array<std::size_t, 3> lengths{3, 4, 2000};
        reveal.begin(lengths, true, 10.0F);
        reveal.advance(10.5F, 4.0F);
        assert(reveal.visible(0) == 2 && reveal.visible(1) == 0 && reveal.visible(2) == 0);
        reveal.advance(11.0F, 4.0F);
        assert(reveal.visible(0) == 3 && reveal.visible(1) == 0);
        reveal.advance(12.0F, 4.0F);
        assert(reveal.visible(1) == 4 && reveal.visible(2) == 0);
        reveal.advance(512.0F, 4.0F);
        assert(reveal.lines()[2].progress == 2000.0F && reveal.visible(2) == 1023);
        reveal.advance(10.0F, 4.0F);
        assert(reveal.visible(0) == 3 && reveal.visible(1) == 4 && reveal.visible(2) == 1023);
        reveal.begin(lengths, false, 10.0F);
        reveal.advance(11.0F, -100.0F);
        assert(reveal.visible(2) == 2000);
        reveal.begin(lengths, true, 10.0F);
        reveal.advance(20.0F, 0.0F);
        assert(reveal.visible(0) == 0);
        reveal.advance(19.0F, 2.0F); // no unsigned wrap on a backwards clock
        assert(reveal.visible(0) == 0);
        assert(wide_length(U"a\U0001f680b") == 4);
        assert(wide_prefix(U"a\U0001f680b", 2) == 1 && wide_prefix(U"a\U0001f680b", 3) == 2);
        const std::array<std::size_t, 3> empty_line{0, 1, 2};
        reveal.begin(empty_line, true, 10.0F);
        reveal.advance(11.0F, 1.0F);
        assert(reveal.visible(1) == 1 && reveal.visible(2) == 0);
        reveal.advance(12.0F, 1.0F);
        assert(reveal.visible(1) == 1 && reveal.visible(2) == 1);
    }
    {
        // WST-75: FLASH_GUI is three pulses of 0.5 s, each full at its start and fading to dark, then it leaves and is
        // reported finished once.
        StoryHudState hud;
        assert(hud.apply(flash("b_synthetic")));
        assert(hud.flashes().size() == 1 && hud.intensity(hud.flashes().front()) > 0.999);
        hud.advance(0.25);
        assert(std::abs(hud.intensity(hud.flashes().front()) - 0.5) < 1e-9);
        hud.advance(0.125);
        assert(std::abs(hud.intensity(hud.flashes().front()) - 0.25) < 1e-9);
        hud.advance(0.125);
        assert(hud.intensity(hud.flashes().front()) > 0.999);
        hud.advance(0.99);
        assert(hud.flashes().size() == 1 && hud.take_finished().empty());
        hud.advance(0.02);
        assert(hud.flashes().empty());
        assert((hud.take_finished() == std::vector<std::string>{"b_synthetic"}) && hud.take_finished().empty());
    }
    {
        // WST-144: a quiet mission's flash has no end of its own; the button's press ends it, once, whatever the case.
        StoryHudState hud;
        hud.flash_until_pressed("b_mission");
        hud.advance(600.0);
        assert(hud.flashes().size() == 1 && hud.take_finished().empty());
        hud.advance(0.25);
        assert(std::abs(hud.intensity(hud.flashes().front()) - 0.5) < 1e-6);
        hud.flash_until_pressed("B_Mission"); // a second mission neither stacks nor restarts the running pulse
        assert(hud.flashes().size() == 1 && std::abs(hud.intensity(hud.flashes().front()) - 0.5) < 1e-6);
        hud.stop_flash("b_other");
        assert(hud.flashes().size() == 1);
        hud.stop_flash("B_MISSION");
        assert(hud.flashes().empty() && (hud.take_finished() == std::vector<std::string>{"b_mission"}));
        hud.stop_flash("b_mission");
        assert(hud.take_finished().empty());
        const st::ConsumerRequest stop{st::Consumer::gui, "GUI_Component_Stop_Flash", {"B_MISSION"}};
        hud.flash_until_pressed("b_mission");
        assert(hud.apply(stop) && hud.flashes().empty());
        assert(hud.apply(stop) && hud.take_finished() == std::vector<std::string>{"b_mission"}); // an idle one: nothing
        assert(hud.apply(flash("b_mission")) && hud.apply(stop) && hud.flashes().empty());
        // A FLASH_GUI for the same button makes the flash a finite one again.
        hud.flash_until_pressed("b_mission");
        hud.advance(5.0);
        assert(hud.apply(flash("b_mission")) && hud.flashes().size() == 1);
        hud.advance(1.51);
        assert(hud.flashes().empty());
        // A new session ends the flash too, and the HUD hears of it.
        static_cast<void>(hud.take_finished());
        hud.flash_until_pressed("b_mission");
        hud.apply(control("LOCK_CONTROLS", "1"));
        hud.reset();
        assert(hud.flashes().empty() && !hud.controls_locked()
            && (hud.take_finished() == std::vector<std::string>{"b_mission"}));
    }
    {
        // The same component (any case) restarts its pulse instead of stacking; another component runs beside it; a
        // negative step moves nothing.
        StoryHudState hud;
        hud.apply(flash("B_One"));
        hud.advance(1.0);
        hud.apply(flash("b_one"));
        hud.apply(flash("b_two"));
        assert(hud.flashes().size() == 2 && hud.flashes().front().elapsed == 0.0);
        hud.advance(-5.0);
        assert(hud.flashes().front().elapsed == 0.0);
    }
    {
        // The list is bounded: a plot cannot grow it without end.
        StoryHudState hud;
        for (int i = 0; i < 200; ++i) hud.apply(flash("b_" + std::to_string(i)));
        assert(hud.flashes().size() == StoryHudState::max_flashes);
    }
    {
        // LOCK_CONTROLS and SCROLL_LOCK: nonzero locks, zero unlocks, independently of each other.
        StoryHudState hud;
        assert(!hud.controls_locked() && !hud.scroll_locked());
        assert(hud.apply(control("LOCK_CONTROLS", "1")) && hud.controls_locked() && !hud.scroll_locked());
        assert(hud.apply(control("SCROLL_LOCK", "1")) && hud.scroll_locked());
        assert(hud.apply(control("LOCK_CONTROLS", "0")) && !hud.controls_locked() && hud.scroll_locked());
        assert(hud.apply(control("SCROLL_LOCK", "0")) && !hud.scroll_locked());
    }
    {
        // HCB-69: a lock reports its start once, so the drag in progress is dropped once; a repeated lock is no new start.
        StoryHudState hud;
        assert(!hud.take_lock_started());
        assert(hud.apply(control("LOCK_CONTROLS", "1")) && hud.apply(control("LOCK_CONTROLS", "1")));
        assert(hud.take_lock_started() && !hud.take_lock_started());
        assert(hud.apply(control("LOCK_CONTROLS", "1")) && !hud.take_lock_started());
        assert(hud.apply(control("LOCK_CONTROLS", "0")) && !hud.take_lock_started());
        assert(hud.apply(control("LOCK_CONTROLS", "1")) && hud.apply(control("LOCK_CONTROLS", "0")) && !hud.take_lock_started());
    }
    {
        // HCB-69: the lock drops the presses on the map, not releases or wheel turns, and leaves windows and battles alone.
        using eawr::viewer::galactic::StoryLockGate;
        constexpr StoryLockGate locked{true, true, false};
        static_assert(locked.drops_button(true, false) && !locked.drops_button(false, false) && !locked.drops_button(true, true));
        static_assert(!StoryLockGate{false, true, false}.drops_button(true, false)); // no lock
        static_assert(!StoryLockGate{true, false, false}.drops_button(true, false)); // a battle or a loading screen
        static_assert(!StoryLockGate{true, true, true}.drops_button(true, false));   // a menu or the battle prompt is open
    }
    {
        // WST-142: fleet combining is on until a plot switches it off, and on again when one switches it on.
        StoryHudState hud;
        assert(hud.fleet_combine());
        assert(hud.apply(control("ENABLE_FLEET_COMBINE", "0")) && !hud.fleet_combine() && !hud.controls_locked());
        assert(hud.apply(control("ENABLE_FLEET_COMBINE", "1")) && hud.fleet_combine());
    }
    {
        // WST-147: a plot's planet-selection lock, apart from the control lock.
        StoryHudState hud;
        assert(!hud.planet_selection_locked());
        assert(hud.apply(control("LOCK_PLANET_SELECTION", "1")) && hud.planet_selection_locked() && !hud.controls_locked());
        assert(hud.apply(control("LOCK_PLANET_SELECTION", "0")) && !hud.planet_selection_locked());
    }
    {
        // WST-145: one forced planet per slot type; a later show moves it, "0" clears the type wherever it was.
        StoryHudState hud;
        const auto slot = [](std::string planet, std::string type, std::string flag) {
            return st::ConsumerRequest{st::Consumer::gui, "SHOW_SPECIAL_SLOT", {std::move(planet), std::move(type), std::move(flag)}};
        };
        assert(hud.apply(slot("Alpha", "CORRUPTION_SLOT", "1")) && hud.special_slots().at("CORRUPTION_SLOT") == "Alpha");
        assert(hud.apply(slot("Beta", "CORRUPTION_SLOT", "1")) && hud.special_slots().at("CORRUPTION_SLOT") == "Beta");
        assert(hud.apply(slot("Alpha", "RAID_SLOT", "1")) && hud.special_slots().size() == 2);
        assert(hud.apply(slot("Alpha", "CORRUPTION_SLOT", "0")) && hud.special_slots().size() == 1 && hud.special_slots().contains("RAID_SLOT"));
        assert(!hud.apply({st::Consumer::gui, "SHOW_SPECIAL_SLOT", {"Alpha"}}));
    }
    {
        // Requests that are not this class's are left alone, never an abort.
        StoryHudState hud;
        assert(!hud.apply({st::Consumer::gui, "FORCE_CLICK_GUI", {"b_x"}}));
        assert(!hud.apply({st::Consumer::gui, "FLASH_GUI", {}}));
        assert(!hud.apply({st::Consumer::control, "LOCK_CONTROLS", {}}));
        assert(!hud.apply({st::Consumer::camera, "LOCK_CONTROLS", {"1"}}));
        assert(!hud.apply({st::Consumer::control, "SOMETHING_ELSE", {"1"}}));
        assert(hud.flashes().empty() && !hud.controls_locked() && !hud.scroll_locked());
    }
    {
        // #236 PR B: the HUD's objective list mirrors the session's through the published events, for any sequence of rewards.
        st::Goals goals(1); st::FakePresentationSink sink;
        StoryTextState view;
        const auto run = [&](st::ObjectiveAction action, std::string identity = {}, std::string text = {}, std::int64_t index = -1, bool visible = true) {
            st::ObjectiveReward reward{action, std::move(identity), {std::move(text), false, 0, st::ObjectiveStatus::incomplete}, visible};
            reward.index = index;
            const auto before = sink.events.size();
            const bool applied = goals.apply(reward, sink);
            for (auto i = before; i < sink.events.size(); ++i) assert(view.apply(sink.events[i]));
            assert(applied || sink.events.size() == before);
            assert(view.objectives() == goals.state().objectives && view.objectives_visible() == goals.state().objectives_visible);
        };
        run(st::ObjectiveAction::add, {}, "a"); run(st::ObjectiveAction::add, {}, "b"); run(st::ObjectiveAction::add, {}, "a");
        run(st::ObjectiveAction::add, {}, "front", 0); run(st::ObjectiveAction::complete, "a"); run(st::ObjectiveAction::fail, "b");
        run(st::ObjectiveAction::replace, "a", "b"); run(st::ObjectiveAction::remove, "front"); run(st::ObjectiveAction::complete, "none");
        run(st::ObjectiveAction::add, {}, "mid", 1);
        run(st::ObjectiveAction::display, {}, {}, -1, false); run(st::ObjectiveAction::remove_all);
        assert(view.objectives().empty() && !view.objectives_visible());
    }
    {
        // #236 PR B review: a reader that falls behind the bounded feed resynchronises from the published objective state, not
        // from the events it lost. 300 objective events arrive in one batch; the feed keeps 256.
        st::Goals goals(1); st::FakePresentationSink sink;
        eawr::platform::LiveStoryFeed feed;
        StoryTextState view;
        std::uint64_t cursor{};
        const auto goals_of = [&](st::Player owner) { return owner == 1 ? &goals.state() : nullptr; };
        for (int i = 0; i < 300; ++i) assert(goals.apply(st::ObjectiveReward{st::ObjectiveAction::add, {}, {"o" + std::to_string(i), false, 0, st::ObjectiveStatus::incomplete}, true}, sink));
        auto batch = std::move(sink.events);
        sink.events.clear();
        feed.publish(batch, goals_of);
        assert(batch.empty() && feed.through() == 300);
        auto got = feed.after(cursor, 1);
        assert(got.incomplete && got.events.size() == eawr::platform::LiveStoryFeed::retention && got.objectives);
        assert(got.objectives->objectives == goals.state().objectives && got.through == 300);
        view.resync(*got.objectives); // the viewer ignores got.events and takes the state
        cursor = got.through;
        assert(view.objectives() == goals.state().objectives && view.objectives().size() == 300);
        // After the resync, ordinary events apply again.
        assert(goals.apply(st::ObjectiveReward{st::ObjectiveAction::complete, "o7", {}, true}, sink));
        batch = std::move(sink.events);
        sink.events.clear();
        feed.publish(batch, goals_of);
        got = feed.after(cursor, 1);
        assert(!got.incomplete && !got.objectives && got.events.size() == 1);
        for (const auto& row : got.events) assert(view.apply(row.event));
        assert(view.objectives() == goals.state().objectives);
        // Another owner sees nothing of this owner's events; a behind reader of that owner gets an empty list.
        assert(feed.after(300, 2).events.empty() && feed.after(0, 2).incomplete && feed.after(0, 2).objectives->objectives.empty());
        assert(feed.after(0, std::nullopt).events.empty());
        // A session change drops the old mirror: a fresh view is empty.
        view = StoryTextState{};
        assert(view.objectives().empty() && view.lines().empty());
    }
    {
        // WST-76: a story camera move of a plot no human seat owns reaches the local screen; one human's never reaches another.
        eawr::platform::LiveStoryFeed feed;
        std::vector<st::PresentationEvent> batch{{3, st::ConsumerRequest{st::Consumer::camera, "POSITION_CAMERA", {"Byss", "0,0,0"}}},
            {2, st::ConsumerRequest{st::Consumer::camera, "SELECT_PLANET", {"Ryloth"}}}};
        feed.publish(batch, [](auto) -> const st::GoalsState* { return nullptr; });
        const auto got = feed.after(0, 1, {1, 2});
        assert(got.events.size() == 1 && got.events.front().event.owner == 3);
        assert(feed.after(0, 2, {1, 2}).events.size() == 2);
    }
    {
        // WST-75 (#11433): so does a forced press, in the window and after it overran. Another human's stays off this screen.
        const auto none = [](st::Player) -> const st::GoalsState* { return nullptr; };
        const auto press = [](st::Player owner, const char* name) {
            return st::PresentationEvent{owner, st::ConsumerRequest{st::Consumer::gui, "FORCE_CLICK_GUI", {name}}};
        };
        eawr::platform::LiveStoryFeed feed;
        std::vector<st::PresentationEvent> batch{press(3, "script"), press(2, "partner")};
        feed.publish(batch, none);
        const auto got = feed.after(0, 1, {1, 2});
        assert(got.events.size() == 1 && got.events.front().event.owner == 3);
        assert(feed.after(0, 2, {1, 2}).events.size() == 2);
        for (int i = 0; i < 300; ++i) batch.push_back({1, flash("filler")});
        feed.publish(batch, none);
        const auto late = feed.after(0, 1, {1, 2});
        assert(late.incomplete && late.forced_clicks.size() == 1 && late.forced_clicks.front().event.owner == 3);
        assert(feed.after(0, 2, {1, 2}).forced_clicks.size() == 2);
    }
    {
        // A single GUI burst can overrun the event window before a viewer reads it.
        // A late reader needs each property's latest value, scoped to its plot owner.
        eawr::platform::LiveStoryFeed feed;
        std::vector<st::PresentationEvent> batch;
        for (int i = 0; i < 300; ++i)
            batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, "GUI_Component_Visibility", {"control_" + std::to_string(i), "1"}}});
        batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, "GUI_Component_Visibility", {"CONTROL_0", "0"}}});
        batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, "GUI_Component_Text", {"control_0", "updated"}}});
        batch.push_back({2, st::ConsumerRequest{st::Consumer::gui, "GUI_Component_Text", {"control_0", "other"}}});
        batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, "FORCE_CLICK_GUI", {"control_0"}}});
        feed.publish(batch, [](st::Player) -> const st::GoalsState* { return nullptr; });
        const auto got = feed.after(0, 1);
        assert(got.incomplete && got.gui_state.size() == 301);
        assert(std::is_sorted(got.gui_state.begin(), got.gui_state.end(), [](const auto& a, const auto& b) { return a.cursor < b.cursor; }));
        const auto& visibility = std::get<st::ConsumerRequest>(got.gui_state[got.gui_state.size() - 2].event.payload);
        const auto& text = std::get<st::ConsumerRequest>(got.gui_state.back().event.payload);
        assert(visibility.reward_name == "GUI_Component_Visibility" && visibility.parameters[1] == "0");
        assert(text.reward_name == "GUI_Component_Text" && text.parameters[1] == "updated");
        const auto other = feed.after(0, 2);
        assert(other.incomplete && other.gui_state.size() == 1);
        assert(std::get<st::ConsumerRequest>(other.gui_state.front().event.payload).parameters[1] == "other");
        assert(feed.after(got.through, 1).gui_state.empty());
        // A forced press survives the window too, however far ahead of the reader it is.
        assert(got.forced_clicks.size() == 1 && feed.after(got.through, 1).forced_clicks.empty());
        std::vector<st::PresentationEvent> burst{{1, st::ConsumerRequest{st::Consumer::gui, "FORCE_CLICK_GUI", {"first"}}}};
        for (int i = 0; i < 300; ++i) burst.push_back({1, flash("filler")});
        feed.publish(burst, [](st::Player) -> const st::GoalsState* { return nullptr; });
        const auto late = feed.after(got.through, 1);
        assert(late.incomplete && late.forced_clicks.size() == 1);
    }
    {
        // WST-136: a selection screen switches its locked choices off in its first burst, far longer than the window.
        // A late reader's gate must still refuse them, or a click on a locked choice reaches the script.
        eawr::platform::LiveStoryFeed feed;
        std::vector<st::PresentationEvent> batch;
        const auto gate_request = [&](const std::string& reward, const std::string& kind, const std::string& name) {
            batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, reward, {kind, name}}});
        };
        gate_request("DISABLE_EVENT", "Tutorial_Click_Gui", "locked");
        gate_request("DISABLE_EVENT", "TUTORIAL_CLICK_GUI", "reopened");
        batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, "FORCE_CLICK_GUI", {"locked_mark"}}});
        gate_request("ENABLE_EVENT", "TUTORIAL_CLICK_GUI", "reopened");
        for (int i = 0; i < 300; ++i) batch.push_back({1, flash("filler")});
        feed.publish(batch, [](st::Player) -> const st::GoalsState* { return nullptr; });
        const auto read = [&](const std::uint64_t cursor, StoryClickGate& gate) {
            const auto got = feed.after(cursor, 1);
            assert(got.incomplete);
            for (const auto& row : got.forced_clicks) {
                const auto& request = std::get<st::ConsumerRequest>(row.event.payload);
                if (request.reward_name != "FORCE_CLICK_GUI")
                    gate.apply(request.reward_name == "ENABLE_EVENT", request.parameters[0], request.parameters[1]);
            }
            return got.forced_clicks.size();
        };
        StoryClickGate gate;
        assert(read(0, gate) == 4);
        assert(!gate.allows("locked") && gate.allows("reopened") && gate.allows("open"));
        assert(feed.after(0, 2, {1, 2}).forced_clicks.empty());
        // Everything off, then one component on again: the earlier switches are gone.
        const auto before = feed.through();
        gate_request("DISABLE_EVENT", "TUTORIAL_ALL", "");
        gate_request("ENABLE_EVENT", "TUTORIAL_CLICK_GUI", "open");
        for (int i = 0; i < 300; ++i) batch.push_back({1, flash("filler")});
        feed.publish(batch, [](st::Player) -> const st::GoalsState* { return nullptr; });
        assert(read(before, gate) == 2);
        assert(gate.allows("open") && !gate.allows("locked") && !gate.allows("reopened"));
        StoryClickGate fresh;
        assert(read(0, fresh) == 3); // the one forced press and the two switches that still count
        assert(fresh.allows("open") && !fresh.allows("locked"));
    }
    {
        // #6706 (WST-75): a lock and its release survive a reader falling behind, whichever of the two left the window.
        const auto none = [](st::Player) -> const st::GoalsState* { return nullptr; };
        eawr::platform::LiveStoryFeed feed;
        StoryHudState hud;
        std::uint64_t cursor{};
        std::vector<st::PresentationEvent> batch;
        const auto letterbox = [](const char* name) { return st::ConsumerRequest{st::Consumer::camera, name, {"0"}}; };
        const auto publish = [&](const int fillers) {
            for (int i = 0; i < fillers; ++i) batch.push_back({1, flash("filler")});
            feed.publish(batch, none);
        };
        const auto read = [&](const bool incomplete) {
            const auto got = feed.after(cursor, 1);
            assert(got.incomplete == incomplete);
            for (const auto& row : got.events) {
                assert(row.cursor > cursor); // in order, and never a row the reader already had
                cursor = row.cursor;
                hud.apply(std::get<st::ConsumerRequest>(row.event.payload));
            }
            cursor = got.through;
            return got.events.size();
        };
        batch = {{1, control("LOCK_CONTROLS", "1")}, {1, control("SCROLL_LOCK", "1")}, {1, letterbox("LETTER_BOX_IN")}};
        publish(0);
        assert(read(false) == 3 && hud.controls_locked() && hud.scroll_locked() && hud.letterbox_on());
        // The releases fall out of the window; another owner's lock is not this reader's.
        batch = {{1, control("LOCK_CONTROLS", "0")}, {1, control("SCROLL_LOCK", "0")}, {1, letterbox("LETTER_BOX_OUT")},
            {2, control("LOCK_CONTROLS", "1")}};
        publish(300);
        assert(read(true) == eawr::platform::LiveStoryFeed::retention + 3);
        assert(!hud.controls_locked() && !hud.scroll_locked() && !hud.letterbox_on() && !hud.letterbox_visible());
        // A lost lock; only the latest request of each kind counts. The older releases are not repeated.
        batch = {{1, control("LOCK_CONTROLS", "0")}, {1, control("LOCK_CONTROLS", "1")}};
        publish(300);
        assert(read(true) == eawr::platform::LiveStoryFeed::retention + 1);
        assert(hud.controls_locked() && !hud.scroll_locked());
        // A request still inside the window is delivered once.
        publish(300);
        batch = {{1, control("LOCK_CONTROLS", "0")}};
        publish(0);
        assert(read(true) == eawr::platform::LiveStoryFeed::retention && !hud.controls_locked());

        // #13349 (WST-142/145/147): so do the planet-selection lock, fleet combining and the forced slots, each slot keyword by itself.
        const auto slot = [](const char* planet, const char* keyword, const char* on) {
            return st::ConsumerRequest{st::Consumer::gui, "SHOW_SPECIAL_SLOT", {planet, keyword, on}}; };
        using Slots = std::map<std::string, std::string>;
        batch = {{1, control("LOCK_PLANET_SELECTION", "1")}, {1, control("ENABLE_FLEET_COMBINE", "0")},
            {1, slot("Kessel", "RAID_SLOT", "1")}, {1, slot("Kessel", "STEAL_SLOT", "1")}};
        publish(0);
        assert(read(false) == 4 && hud.planet_selection_locked() && !hud.fleet_combine() && hud.special_slots().size() == 2);
        batch = {{1, control("LOCK_PLANET_SELECTION", "0")}, {1, control("ENABLE_FLEET_COMBINE", "1")}, {1, slot("Kessel", "RAID_SLOT", "0")},
            {1, slot("Byss", "CORRUPTION_SLOT", "1")}, {1, slot("Ryloth", "CORRUPTION_SLOT", "1")}, {2, control("LOCK_PLANET_SELECTION", "1")}};
        publish(300);
        assert(read(true) == eawr::platform::LiveStoryFeed::retention + 4); // the latest Corruption request only
        assert(!hud.planet_selection_locked() && hud.fleet_combine()
            && (hud.special_slots() == Slots{{"CORRUPTION_SLOT", "Ryloth"}, {"STEAL_SLOT", "Kessel"}}));
        batch = {{1, control("ENABLE_FLEET_COMBINE", "0")}, {1, control("LOCK_PLANET_SELECTION", "1")}};
        publish(300);
        assert(read(true) == eawr::platform::LiveStoryFeed::retention + 2 && hud.planet_selection_locked() && !hud.fleet_combine());

        // WGUI-104: a script's advisor hint switches, each mode by itself; another player's switch is not this reader's.
        const auto hints = [](const char* mode, const char* on) {
            return st::ConsumerRequest{st::Consumer::control, std::string(st::advisor_hints_request), {mode, on}}; };
        const auto before_hints = cursor;
        batch = {{1, hints("Galactic", "0")}, {1, hints("Space", "0")}, {1, hints("Galactic", "1")}, {2, hints("Land", "0")}};
        publish(300);
        const auto switched = feed.after(before_hints, 1);
        const auto hint_of = [&](const std::size_t at) { return std::get<st::ConsumerRequest>(switched.events[at].event.payload).parameters; };
        assert(switched.incomplete && switched.events.size() == eawr::platform::LiveStoryFeed::retention + 2
            && hint_of(0) == (std::vector<std::string>{"Space", "0"}) && hint_of(1) == (std::vector<std::string>{"Galactic", "1"}));
        cursor = switched.through;

        // The music a script stopped, and the command-bar movie, whoever owns its plot: the latest request of each comes first.
        const auto bar = [](const char* name, std::vector<std::string> parameters) {
            return st::ConsumerRequest{st::Consumer::movie, name, std::move(parameters)}; };
        const auto before = cursor;
        batch = {{1, {st::ConsumerRequest{st::Consumer::control, "STOP_ALL_MUSIC", {}}}}, {7, bar("COMMANDBAR_MOVIE", {"Speaker_Loop", "1"})},
            {1, {st::ConsumerRequest{st::Consumer::control, "RESUME_MODE_BASED_MUSIC", {}}}}, {7, bar("STOP_COMMANDBAR_MOVIE", {})}};
        publish(300);
        const auto lost = feed.after(before, 1);
        const auto name_of = [&](const std::size_t at) { return std::get<st::ConsumerRequest>(lost.events[at].event.payload).reward_name; };
        assert(lost.incomplete && lost.events.size() == eawr::platform::LiveStoryFeed::retention + 2
            && name_of(0) == "RESUME_MODE_BASED_MUSIC" && name_of(1) == "STOP_COMMANDBAR_MOVIE");
    }
    {
        // #12261 (WST-144): a script's stop survives a reader falling behind, and every flash change counts in feed order.
        // StoryFeedPass is the viewer's own pass; the summary's window is stood in for by a flag.
        const auto none = [](st::Player) -> const st::GoalsState* { return nullptr; };
        const auto quiet = [] { return st::SummaryRequest{st::SummaryAction::refresh_or_flash, {}, {}}; };
        const auto open = [] { return st::SummaryRequest{st::SummaryAction::open, {}, {}}; };
        const auto stop = [](std::string name) { return st::ConsumerRequest{st::Consumer::gui, "GUI_Component_Stop_Flash", {std::move(name)}}; };
        struct Seat {
            eawr::platform::LiveStoryFeed feed;
            StoryHudState hud;
            StoryFeedPass pass;
            bool window_open{};
            std::map<std::string, double> buttons; // what the HUD last wrote to each control
            std::size_t frame(const bool incomplete, const std::set<st::Player>& humans = {1}) {
                pass.read(hud, "b_story", [&](const std::uint64_t cursor) { return feed.after(cursor, 1, humans); },
                    [&](const auto& published) { assert(published.incomplete == incomplete); },
                    [&](const auto& row) {
                        const auto* summary = std::get_if<st::SummaryRequest>(&row.event.payload);
                        if (summary && summary->action == st::SummaryAction::open) window_open = true;
                        return summary && summary->action == st::SummaryAction::refresh_or_flash && !window_open;
                    },
                    [](const st::ConsumerRequest& request) {
                        return request.reward_name == "FLASH_PRODUCTION_CHOICE" ? std::vector<std::string>{"b_build"} : std::vector<std::string>{};
                    });
                const auto requests = pass.take_requests().size();
                draw();
                return requests;
            }
            void draw() {
                hud.draw([&](const std::string& name, const std::optional<double> level) { buttons[name] = level.value_or(0.0); });
            }
            [[nodiscard]] bool flashing(const std::string_view name = "b_story") const {
                return std::any_of(hud.flashes().begin(), hud.flashes().end(), [&](const auto& row) { return row.component == name; });
            }
        };
        const auto publish = [&](Seat& seat, std::vector<st::PresentationEvent> batch, const int fillers) {
            for (int i = 0; i < fillers; ++i) batch.push_back({1, flash("filler")});
            seat.feed.publish(batch, none);
        };
        Seat seat;
        publish(seat, {{1, quiet()}}, 0);
        seat.frame(false);
        assert(seat.flashing());
        // The stop is in the lost part. It is found under any spelling of the name.
        publish(seat, {{1, stop("B_STORY")}}, 300);
        seat.frame(true);
        assert(!seat.flashing());
        // The flash that ended before the next overflow does not come back.
        publish(seat, {}, 300);
        seat.frame(true);
        assert(!seat.flashing());
        // The mission and its stop are both lost: no flash is left. A later mission keeps its flash.
        publish(seat, {{1, quiet()}, {1, stop("b_story")}}, 300);
        seat.frame(true);
        assert(!seat.flashing());
        publish(seat, {{1, stop("b_story")}, {1, quiet()}}, 300);
        seat.frame(true);
        assert(seat.flashing());
        // The press always ends it, and an older stop is not told again.
        seat.hud.stop_flash("b_story");
        publish(seat, {{1, quiet()}}, 0);
        seat.frame(false);
        assert(seat.flashing());
        publish(seat, {}, 300);
        seat.frame(true);
        assert(seat.flashing());
        // Another human's stop is not this seat's. The stop of a plot nobody plays is, like its missions.
        publish(seat, {{2, stop("b_story")}}, 300);
        seat.frame(true, {1, 2});
        assert(seat.flashing());
        publish(seat, {{3, stop("b_story")}}, 0);
        seat.frame(false, {1, 2});
        assert(!seat.flashing());
        publish(seat, {{3, quiet()}}, 0);
        seat.frame(false, {1, 2});
        assert(seat.flashing());
        publish(seat, {{3, stop("b_story")}}, 300);
        seat.frame(true, {1, 2});
        assert(!seat.flashing());
        {
            // A quiet mission and its stop are published after the summary has read the frame's feed. Both parts of the HUD
            // share that read, so the pair stays together for the next frame.
            Seat split;
            assert(split.frame(false) == 0);
            publish(split, {{1, quiet()}, {1, stop("B_Story")}}, 0);
            assert(split.pass.take_requests().empty()); // the HUD's part of the same frame
            split.draw();
            assert(!split.flashing());
            assert(split.frame(false) == 1 && !split.flashing());
            assert(split.frame(false) == 0 && !split.flashing());
            publish(split, {{1, quiet()}}, 0);
            split.frame(false);
            assert(split.flashing());
            // The press ends any flash.
            split.hud.stop_flash("b_story");
            split.frame(false);
            assert(!split.flashing() && split.buttons.at("b_story") == 0.0);
        }
        {
            // One frame: a finite flash, its stop, then a quiet mission. The mission's flash is the last change.
            Seat order;
            publish(order, {{1, flash("b_story")}, {1, stop("b_story")}, {1, quiet()}}, 0);
            order.frame(false);
            order.hud.advance(2.0);
            assert(order.flashing());
            // A finite flash after the mission: three pulses, then the end.
            publish(order, {{1, quiet()}, {1, flash("b_story")}}, 0);
            order.frame(false);
            assert(order.flashing());
            order.hud.advance(2.0);
            assert(!order.flashing());
        }
        {
            // The button is lit, a quarter second into a pulse. A stop or a finite start before the new mission starts the
            // pulse again; a mission alone keeps its phase.
            const auto lit = [&](Seat& reset) {
                publish(reset, {{1, quiet()}}, 0);
                reset.frame(false);
                reset.hud.advance(0.25);
                assert(std::abs(reset.hud.intensity(reset.hud.flashes().front()) - 0.5) < 1e-9);
            };
            const auto finite = [] { return flash("b_story"); };
            for (const auto& first : {stop("b_story"), finite()}) {
                Seat reset;
                lit(reset);
                publish(reset, {{1, first}, {1, quiet()}}, 0);
                reset.frame(false);
                assert(reset.hud.flashes().size() == 1 && reset.hud.intensity(reset.hud.flashes().front()) > 0.999);
                assert(reset.buttons.at("b_story") > 0.999);
                reset.hud.advance(2.0);
                assert(reset.flashing());
            }
            Seat kept;
            lit(kept);
            publish(kept, {{1, quiet()}}, 0);
            kept.frame(false);
            assert(std::abs(kept.buttons.at("b_story") - 0.5) < 1e-9);
        }
        {
            // At the limit of flashes a stop makes room for the next start of the same frame.
            Seat full;
            std::vector<st::PresentationEvent> batch{{1, quiet()}, {1, flash("b_a")}};
            for (std::size_t i = 2; i < StoryHudState::max_flashes; ++i) batch.push_back({1, flash("b_" + std::to_string(i))});
            publish(full, std::move(batch), 0);
            full.frame(false);
            assert(full.hud.flashes().size() == StoryHudState::max_flashes);
            publish(full, {{1, stop("b_story")}, {1, flash("b_b")}, {1, stop("b_a")}, {1, quiet()}}, 0);
            full.frame(false);
            assert(full.hud.flashes().size() == StoryHudState::max_flashes);
            assert(full.flashing("b_b") && full.flashing() && !full.flashing("b_a"));
            assert(full.buttons.at("b_b") > 0.999 && full.buttons.at("b_a") == 0.0);
        }
        {
            // A stop and a new flash in one frame, frame after frame: the button shows the new flash, not the resting look.
            Seat again;
            publish(again, {{1, flash("b_x")}}, 0);
            again.frame(false);
            for (int i = 0; i < 3; ++i) {
                again.hud.advance(0.25);
                publish(again, {{1, stop("b_x")}, {1, flash("b_x")}}, 0);
                again.frame(false);
                assert(again.buttons.at("b_x") > 0.999);
            }
            // The build button of a production choice is flashed at its row too.
            publish(again, {{1, st::ConsumerRequest{st::Consumer::gui, "FLASH_PRODUCTION_CHOICE", {"Unit"}}}, {1, stop("b_build")}}, 0);
            again.frame(false);
            assert(!again.flashing("b_build"));
        }
        {
            // The window opens at its row: a mission before it flashes the button, one after it does not. A new session reads
            // its own feed from the start.
            Seat window;
            publish(window, {{1, open()}, {1, quiet()}}, 0);
            window.frame(false);
            assert(!window.flashing());
            Seat before;
            publish(before, {{1, quiet()}, {1, open()}}, 0);
            before.frame(false);
            assert(before.flashing());
            before.feed = {};
            before.pass.reset();
            before.hud.reset();
            before.window_open = false;
            publish(before, {{1, flash("b_x")}}, 0);
            assert(before.frame(false) == 1 && !before.flashing() && before.flashing("b_x") && before.buttons.at("b_story") == 0.0);
        }
    }
    {
        // #13464 (WST-124): the tutorial arrows of a display that fell behind, or that read nothing during a battle, are those of one
        // that read every request. `rules` takes the requests without any feed, and each battle tick drops what it must.
        using Feed = eawr::platform::LiveStoryFeed;
        using Arrows = TutorialArrowList;
        const auto none = [](st::Player) -> const st::GoalsState* { return nullptr; };
        const auto is_button = [](const std::string& name) { return name.starts_with("b_"); };
        const auto gui = [](const char* name, std::vector<std::string> parameters) {
            return st::ConsumerRequest{st::Consumer::gui, name, std::move(parameters)}; };
        const auto button = [&](const char* name, std::string label) { return gui("FLASH_GUI", {name, std::move(label)}); };
        const auto planet = [&](const char* region, const char* index, std::string label, const char* keep) {
            return gui("FLASH_PLANET_GUI", {"Kessel", region, index, std::move(label), keep}); };
        const auto hide = [&](std::string label) { return gui("HIDE_TUTORIAL_CURSOR", {std::move(label)}); };
        struct Display {
            StoryHudState hud; StoryFeedPass pass; Arrows arrows; unsigned resyncs{}, moves{}; std::size_t lost{};
        };
        struct Scene {
            Feed feed; Display steady, late, away; Arrows rules; std::vector<st::PresentationEvent> batch;
            void add(st::ConsumerRequest request, const st::Player owner = 1) { batch.push_back({owner, std::move(request)}); }
        };
        const auto read = [&](Scene& scene, Display& display) {
            display.pass.read(display.hud, "b_story", [&](const std::uint64_t cursor) { return scene.feed.after(cursor, 1, {1, 2}); },
                [&](const auto& published) { display.resyncs += published.incomplete; display.lost = published.lost_arrows.size(); },
                [](const auto&) { return false; }, [](const auto&) { return std::vector<std::string>{}; });
            for (const auto& request : display.pass.take_requests())
                static_cast<void>(display.arrows.apply(request, is_button, [&](const auto&) { ++display.moves; }));
        };
        const auto tick = [&](Scene& scene, const bool battle = false) { // the steady display reads after every one
            const auto still = [](const auto&) {};
            for (const auto& event : scene.batch)
                if (const auto* request = std::get_if<st::ConsumerRequest>(&event.payload); request && event.owner == 1)
                    static_cast<void>(scene.rules.apply({*request, StoryFeedPass::Request::Kind::live, battle}, is_button, still));
            if (battle) static_cast<void>(scene.rules.apply({{st::Consumer::control, std::string(eawr::platform::story_battle_request), {}},
                StoryFeedPass::Request::Kind::live}, is_button, still));
            scene.feed.publish(scene.batch, none, Feed::Clock::time_point{}, battle ? std::set<st::Player>{1} : std::set<st::Player>{});
            read(scene, scene.steady);
            if (!battle) read(scene, scene.away);
            assert(scene.steady.resyncs == 0 && scene.steady.arrows.places() == scene.rules.places());
        };
        const auto fill = [&](Scene& scene, const int rows, const bool battle = false) {
            for (int i = 0; i < rows; ++i) {
                scene.batch.push_back({1, st::SoundRequest{"other rows"}});
                if (i % 100 == 99) tick(scene, battle);
            }
            tick(scene, battle);
        };
        const auto labels = [](const Display& display) { // the places up to the last one taken; a free one is a dot
            std::string all, free;
            for (const auto& place : display.arrows.places()) {
                if (!place) { free += ". "; continue; }
                all += std::exchange(free, {}) + (place->label.empty() ? "-" : place->label) + " ";
            }
            return all;
        };
        const auto taken = [](const Display& display) {
            const auto& places = display.arrows.places();
            return static_cast<std::size_t>(std::count_if(places.begin(), places.end(), [](const auto& place) { return place.has_value(); }));
        };
        const auto same = [&](Scene& scene) {
            read(scene, scene.late);
            return scene.late.arrows.places() == scene.steady.arrows.places() && scene.away.arrows.places() == scene.steady.arrows.places();
        };

        // Two arrows with one label, one without, a flashed picture and a planet without a valid slot; a lost hide of each, and one
        // that finds nothing. The lost requests neither flash nor move the camera.
        Scene scene;
        scene.add(button("b_a", "L")); scene.add(button("b_b", "")); scene.add(button("b_c", "L"));
        tick(scene); assert(same(scene) && labels(scene.late) == "L - L ");
        scene.late.hud.advance(60.0);
        scene.add(hide("L")); scene.add(hide("ABSENT")); scene.add(hide("")); scene.add(button("picture", "P"));
        scene.add(planet("FLASH_FLEET", "3", "F", "")); scene.add(planet("FLASH_PLANET", "", "N", ""));
        scene.add(gui("FLASH_PRODUCTION_CHOICE", {"Unit", "U"})); scene.add(button("b_d", "D")); scene.add(button("b_other", "O"), 2);
        fill(scene, 300);
        assert(same(scene) && labels(scene.late) == "N U L D " && scene.late.arrows.places()[2]->name == "b_c");
        assert(scene.late.resyncs == 1 && scene.late.moves == 0 && scene.steady.moves == 1 && scene.late.hud.flashes().empty());

        // A battle drops all but the kept planet arrow: the ones from before it, whose request the late display had read or lost, and
        // the ones asked for while it ran. A hide after it cannot hit a dropped one, and the places
        // of those are free again. What comes when it is over stays.
        scene.add(planet("FLASH_PLANET", "", "L", "keep")); tick(scene);
        fill(scene, 10, true);
        scene.add(button("b_e", "L")); scene.add(planet("FLASH_TROOPS", "", "K", "1")); fill(scene, 10, true);
        assert(labels(scene.steady) == ". K . . L ");
        scene.add(button("b_f", "L")); scene.add(hide("L")); scene.add(button("b_g", "G")); tick(scene);
        assert(labels(scene.steady) == "G K . . L " && scene.away.arrows.places() == scene.steady.arrows.places()); // without an overflow
        fill(scene, 300);
        assert(same(scene) && labels(scene.late) == "G K . . L " && scene.late.resyncs == 2);
        // A battle that is the only news, inside the window and lost.
        for (const int rows : {0, 300}) {
            Scene only;
            only.add(button("b_a", "")); tick(only); assert(same(only) && labels(only.late) == "- ");
            fill(only, 0, true); fill(only, rows);
            assert(same(only) && only.late.arrows.empty() && only.late.resyncs == (rows ? 1U : 0U));
        }

        // #13568: a freed place is used again, so a hide takes the newer of two arrows with one label when that one stands in front.
        for (const int rows : {0, 300}) {
            Scene places;
            places.add(button("b_p", "P")); places.add(button("b_first", "L")); places.add(hide("P"));
            places.add(button("b_second", "L")); places.add(hide("L")); fill(places, rows);
            assert(same(places) && labels(places.late) == ". L " && places.late.arrows.places()[1]->name == "b_first");
        }
        // A kept planet arrow from a battle holds its place but is not for the galaxy, and it moves no camera there. With all ten
        // places taken a new arrow is not added; a hide frees the place of the one that is not drawn.
        for (const int rows : {0, 300}) {
            Scene mode;
            mode.add(planet("FLASH_PLANET", "", "MAP", "keep")); tick(mode); assert(same(mode));
            mode.add(planet("FLASH_PLANET", "", "BATTLE", "keep")); tick(mode, true);
            for (int i = 0; i < 9; ++i) mode.add(button("b_a", std::to_string(i)));
            fill(mode, rows);
            assert(same(mode) && labels(mode.late) == "MAP BATTLE 0 1 2 3 4 5 6 7 ");
            assert(mode.late.arrows.places()[0]->shows_on_galaxy() && !mode.late.arrows.places()[1]->shows_on_galaxy());
            assert(mode.steady.moves == 1 && mode.late.moves == 1 && mode.away.moves == 1);
            mode.add(hide("BATTLE")); mode.add(button("b_a", "NEW")); fill(mode, rows);
            assert(same(mode) && labels(mode.late) == "MAP NEW 0 1 2 3 4 5 6 7 " && mode.late.arrows.places()[1]->shows_on_galaxy());
        }
        // The feed leaves out a request that came ten times already. The mode does not count for that, because by then every place is
        // taken: five from the map and five from the battle here, and one more after a hide.
        {
            Scene again;
            const auto keep = planet("FLASH_PLANET", "", "K", "keep");
            for (int i = 0; i < 5; ++i) again.add(keep);
            tick(again);
            for (int i = 0; i < 12; ++i) again.add(keep);
            tick(again, true);
            again.add(keep); again.add(hide("K")); again.add(keep); fill(again, 300);
            assert(same(again) && taken(again.late) == Arrows::capacity && again.late.lost == Arrows::capacity + 2);
            for (std::size_t i = 0; i < Arrows::capacity; ++i) assert(again.late.arrows.places()[i]->shows_on_galaxy() == (i < 5));
        }

        // Mixed requests, many times the window, on the map and across battles. The late display reads after every 300th to 900th row.
        std::uint32_t seed = 13464;
        const auto pick = [&](const std::uint32_t of) { seed = seed * 1664525U + 1013904223U; return (seed >> 16U) % of; };
        for (const bool battles : {false, true}) {
            Scene mixed;
            std::size_t most{}, checks{};
            bool battle = false;
            for (int round = 0; round < 40; ++round) {
                const auto rows = 300 + pick(600);
                for (std::uint32_t row = 0; row < rows; ++row) {
                    const std::string label = std::array<const char*, 4>{"", "A", "B", "C"}[pick(4)];
                    switch (pick(12)) {
                    case 0: case 1: mixed.add(button(pick(2) ? "b_a" : "b_b", label)); break;
                    case 2: mixed.add(button("picture", label)); break;
                    case 3: mixed.add(planet("FLASH_FLEET", pick(2) ? "1" : "7", label, pick(2) ? "keep" : "")); break;
                    case 4: mixed.add(planet(pick(4) ? "FLASH_PLANET" : "nothing", "", label, pick(2) ? "keep" : "")); break;
                    case 5: mixed.add(gui("FLASH_PRODUCTION_CHOICE", {"Unit", label})); break;
                    case 6: case 7: case 8: mixed.add(hide(label)); break;
                    case 9: mixed.add(button("b_other", label), 2); break;
                    default: mixed.batch.push_back({1, st::SoundRequest{"other rows"}});
                    }
                    if (pick(20) == 0) {
                        tick(mixed, battle);
                        most = std::max(most, taken(mixed.steady));
                        if (battles && pick(6) == 0) battle = !battle;
                    }
                }
                battle = false;
                tick(mixed);
                assert(same(mixed));
                checks += !mixed.steady.arrows.empty();
            }
            assert(mixed.late.resyncs == 40 && most == Arrows::capacity && checks > 10);
        }

        // The memory. A script that repeats one request fills nothing: ten of it are enough. Beyond the bound the oldest requests are
        // forgotten; a display that missed those shows what the remembered ones leave, so no arrow stays up for good.
        Scene bound;
        const auto repeat = [&](const st::ConsumerRequest& request) {
            for (int i = 0; i < 3000; ++i) { bound.add(request); if (i % 100 == 99) tick(bound); }
        };
        repeat(gui("FLASH_PRODUCTION_CHOICE", {"Unit", "U"})); repeat(button("picture", "U")); fill(bound, 300);
        assert(same(bound) && taken(bound.late) == Arrows::capacity && bound.late.lost == 2 * Arrows::capacity);
        repeat(hide("U")); fill(bound, 300);
        assert(same(bound) && bound.late.arrows.empty() && bound.late.lost == Arrows::capacity);
        bound.add(button("b_old", "OLD")); bound.add(button("b_stays", "STAYS")); tick(bound); assert(same(bound));
        bound.add(hide("OLD"));
        for (int i = 0; i < 1000; ++i) {
            bound.add(button("b_a", std::to_string(i))); bound.add(hide(std::to_string(i)));
            if (i % 50 == 49) tick(bound);
        }
        bound.add(button("b_last", "LAST")); fill(bound, 300);
        read(bound, bound.late);
        assert(bound.late.lost == Feed::arrow_retention && labels(bound.steady) == "LAST STAYS " && labels(bound.late) == "LAST ");
    }
    {
        // A disabled shell is hidden; re-enabling does not show it. A later
        // visibility request can show a disabled shell. Both outcomes must
        // survive a reader falling behind the presentation feed.
        eawr::platform::LiveStoryFeed feed;
        std::vector<st::PresentationEvent> batch;
        const auto add = [&](std::string reward, std::string name, std::string value) {
            batch.push_back({1, st::ConsumerRequest{st::Consumer::gui, std::move(reward), {std::move(name), std::move(value)}}});
        };
        add("GUI_Component_Visibility", "ShellA", "1");
        add("GUI_Component_Enable", "ShellA", "0");
        add("GUI_Component_Enable", "ShellA", "1");
        add("GUI_Component_Enable", "ShellB", "0");
        add("GUI_Component_Visibility", "ShellB", "1");
        for (int i = 0; i < 300; ++i) batch.push_back({1, flash("filler")});
        feed.publish(batch, [](st::Player) -> const st::GoalsState* { return nullptr; });
        const auto got = feed.after(0, 1);
        assert(got.incomplete && got.gui_state.size() == 5);
        bool a_visible = false, b_visible = false;
        for (const auto& row : got.gui_state) {
            const auto& request = std::get<st::ConsumerRequest>(row.event.payload);
            if (const auto visible = story_shell_visibility_effect(request)) {
                if (request.parameters.front() == "ShellA") a_visible = *visible;
                if (request.parameters.front() == "ShellB") b_visible = *visible;
            }
        }
        assert(!a_visible && b_visible);
        assert(feed.after(0, 2).gui_state.empty());
    }
    {
        // legacy #6681: goal rows are kept for a reader that fell behind too, so the story summary rebuilds its goal list
        // from the owner's published state instead of from lost events. 300 goals arrive in one batch; the feed keeps 256.
        st::Goals goals(1); st::FakePresentationSink sink;
        eawr::platform::LiveStoryFeed feed;
        const auto goals_of = [&](st::Player owner) { return owner == 1 ? &goals.state() : nullptr; };
        for (int i = 0; i < 300; ++i)
            assert(goals.dialog(st::Dialog{"dialog_" + std::to_string(i), "", "tag_" + std::to_string(i), i, false, false, std::nullopt},
                st::LocalPresentation{}, sink));
        auto batch = std::move(sink.events);
        sink.events.clear();
        feed.publish(batch, goals_of);
        const auto got = feed.after(0, 1);
        assert(got.incomplete && got.objectives && got.objectives->goals == goals.state().goals && got.objectives->goals.size() == 300);
        assert(got.objectives->goals.front().tag == "tag_299"); // newest first, as the session keeps them
        // A second human does not inherit the first human's goals.
        const auto other = feed.after(0, 2, {1, 2});
        assert(other.objectives && other.objectives->goals.empty());
    }
    {
        // #12454: both humans see an unseated plot's missions, but never each other's.
        eawr::platform::LiveStoryFeed feed;
        st::Goals first(1), second(2), shared(3);
        st::FakePresentationSink sink;
        st::LocalPresentation local;
        local.defer_summary_state = true;
        const auto dialog = [&](st::Goals& goals, const std::string& tag, bool popup = true) {
            assert(goals.dialog(st::Dialog{"dialog", "", tag, 1, popup, false, std::nullopt}, local, sink));
        };
        const auto publish = [&] {
            feed.publish(sink.events, [&](st::Player owner) {
                return owner == 1 ? &first.state() : owner == 2 ? &second.state() : &shared.state();
            });
        };
        const auto burst = [&] {
            for (std::size_t i = 0; i <= feed.retention; ++i) sink.events.push_back({1, flash("panel")});
        };
        const auto opens = [](const eawr::platform::LiveStoryPresentations& got) {
            std::vector<std::string> tags;
            for (const auto& row : got.events)
                if (const auto* ask = std::get_if<st::SummaryRequest>(&row.event.payload);
                    ask && ask->action == st::SummaryAction::open) tags.push_back(ask->tag);
            return tags;
        };
        const auto goals = [](const eawr::platform::LiveStoryPresentations& got) {
            assert(got.incomplete && got.objectives);
            std::set<std::string> tags;
            for (const auto& goal : got.objectives->goals) assert(tags.insert(goal.tag).second);
            return tags;
        };
        dialog(shared, "intro");
        dialog(first, "one");
        dialog(second, "two");
        dialog(first, "quiet", false); // a quiet update must not cancel an open
        publish();
        burst();
        dialog(second, "recent"); // still in the window
        publish();
        const auto one = feed.after(0, 1, {1, 2});
        const auto two = feed.after(0, 2, {1, 2});
        assert((goals(one) == std::set<std::string>{"intro", "one", "quiet"}));
        assert((goals(two) == std::set<std::string>{"intro", "two", "recent"}));
        assert((opens(one) == std::vector<std::string>{"intro", "one"}));
        assert((opens(two) == std::vector<std::string>{"intro", "recent"}));
        burst();
        publish();
        const auto again = feed.after(one.through, 1, {1, 2});
        assert(goals(again) == goals(one) && opens(again).empty());
    }
    {
        // legacy #6634: Letter_Box_In / Letter_Box_Out. The seconds are the slide; 0 is at once; the target and the slid fraction
        // are separate (the GUI follows the target, the bands the slide); a request that is not a letterbox one, or whose
        // seconds are not a finite non-negative number, is ignored.
        using st::Consumer;
        StoryHudState view;
        const auto letterbox = [&](const char* name, const char* seconds) {
            return view.apply(st::ConsumerRequest{Consumer::camera, name, {seconds}});
        };
        assert(!view.letterbox_on() && !view.letterbox_visible() && view.letterbox_progress() == 0.0F);
        assert(letterbox("LETTER_BOX_IN", "2") && view.letterbox_on() && view.letterbox_visible() && view.letterbox_progress() == 0.0F);
        view.advance(1.0);
        assert(view.letterbox_progress() > 0.49F && view.letterbox_progress() < 0.51F); // half way after half the slide
        view.advance(5.0);
        assert(view.letterbox_progress() == 1.0F && view.letterbox_on());
        assert(letterbox("LETTER_BOX_OUT", "2") && !view.letterbox_on() && view.letterbox_visible()); // still sliding out
        view.advance(1.0);
        assert(view.letterbox_progress() > 0.49F && view.letterbox_progress() < 0.51F);
        view.advance(1.5);
        assert(view.letterbox_progress() == 0.0F && !view.letterbox_visible());
        assert(letterbox("LETTER_BOX_IN", "0") && view.letterbox_progress() == 1.0F); // at once, before any frame
        assert(letterbox("LETTER_BOX_OUT", "0") && view.letterbox_progress() == 0.0F && !view.letterbox_visible());
        assert(letterbox("LETTER_BOX_IN", "0.5"));
        view.advance(0.25);
        assert(view.letterbox_progress() > 0.49F && view.letterbox_progress() < 0.51F);
        assert(!letterbox("LETTER_BOX_IN", "-1") && !letterbox("LETTER_BOX_IN", "soon") && !letterbox("LETTER_BOX_OUT", "")
            && !letterbox("LETTER_BOX_OUT", "inf") && !letterbox("LETTER_BOX_OUT", "nan") && !letterbox("LETTER_BOX_IN", "2x"));
        assert(view.letterbox_on()); // a refused request changed nothing
        assert(!view.apply(st::ConsumerRequest{Consumer::camera, "OTHER_CAMERA", {"1"}}) && !view.apply(st::ConsumerRequest{Consumer::camera, "LETTER_BOX_IN", {}}));
        view = StoryHudState{}; // a new or loaded session
        assert(!view.letterbox_on() && !view.letterbox_visible());
    }
    {
        // WST-135: a screen text another player's plot asked for reaches the local reader; its other requests do not.
        using st::Consumer;
        eawr::platform::LiveStoryFeed feed;
        std::vector<st::PresentationEvent> batch;
        batch.push_back({7, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_PANEL", "-1"}}});
        batch.push_back({7, st::ConsumerRequest{Consumer::gui, "FLASH_GUI", {"b"}}});
        feed.publish(batch, [](st::Player) { return static_cast<const st::GoalsState*>(nullptr); });
        const auto got = feed.after(0, 1);
        assert(got.events.size() == 1 && got.events[0].event.owner == 7);
        StoryTextState view;
        assert(view.apply(got.events[0].event) && view.lines().size() == 1 && view.lines()[0].text_id == "TEXT_PANEL");
        assert(feed.after(0, 7).events.size() == 2 && feed.after(0, std::nullopt).events.empty() && feed.after(got.through, 1).events.empty());
        // Another player's plot also takes its line off again, and shows its command-bar movie.
        batch.push_back({7, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_PANEL", "", "", "remove"}}});
        batch.push_back({7, st::ConsumerRequest{Consumer::movie, "COMMANDBAR_MOVIE", {"Speaker_Loop", "0"}}});
        feed.publish(batch, [](st::Player) { return static_cast<const st::GoalsState*>(nullptr); });
        const auto later = feed.after(got.through, 1);
        assert(later.events.size() == 2 && view.apply(later.events[0].event) && view.lines().empty());
        const auto* movie = std::get_if<st::ConsumerRequest>(&later.events[1].event.payload);
        assert(movie && movie->consumer == Consumer::movie);
        // The intro dialog of a plot another player owns: its goal row and summary request reach the local seat (#10764).
        batch.push_back({7, st::GoalChanged{"intro_tag", std::nullopt}});
        batch.push_back({7, st::SummaryRequest{st::SummaryAction::open, "intro_tag", 0}});
        batch.push_back({8, st::SoundRequest{"other_seat_sound"}});
        feed.publish(batch, [](st::Player) { return static_cast<const st::GoalsState*>(nullptr); });
        const auto intro = feed.after(later.through, 1);
        assert(intro.events.size() == 2 && std::holds_alternative<st::GoalChanged>(intro.events[0].event.payload)
            && std::holds_alternative<st::SummaryRequest>(intro.events[1].event.payload));
        // Two humans: player 7 is seated, so its dialog stays off seat 1; player 7 still gets its own.
        const std::set<st::Player> humans{1, 7};
        assert(feed.after(later.through, 1, humans).events.empty() && feed.after(later.through, 7, humans).events.size() == 2);
    }
    {
        // WST-73: a full-screen movie waits for its host, and what the story asked for after it waits for the movie.
        using st::Consumer;
        const auto none = [](st::Player) { return static_cast<const st::GoalsState*>(nullptr); };
        const auto text = [](const std::string& id) { return st::PresentationEvent{1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {id}}}; };
        const auto movie = [](const std::string& name) {
            return st::PresentationEvent{7, st::ConsumerRequest{Consumer::movie, std::string(st::full_movie_request), {name}}};
        };
        const auto ids = [](const eawr::platform::LiveStoryPresentations& got) {
            std::string all;
            for (const auto& row : got.events) all += std::get<st::ConsumerRequest>(row.event.payload).parameters.front() + " ";
            return all;
        };
        const std::vector<st::PresentationEvent> rows{text("before"), movie("one"), text("between"), movie("two"), text("after")};
        eawr::platform::LiveStoryFeed plain;
        auto batch = rows;
        plain.publish(batch, none);
        assert(!plain.movie() && ids(plain.after(0, 1)) == "before one between two after " && plain.after(0, 1).through == 5);

        eawr::platform::LiveStoryFeed feed;
        feed.play_movies(true);
        batch = rows;
        feed.publish(batch, none);
        assert((feed.movie() == eawr::platform::LiveStoryMovie{2, "one"}));
        auto got = feed.after(0, 1);
        assert(ids(got) == "before one " && got.through == 2 && !got.incomplete);
        assert(feed.after(got.through, 1).events.empty() && feed.after(got.through, 1).through == 2);
        assert(feed.after(0, std::nullopt).through == 2); // an unknown owner's reader does not run past the movie either
        assert(!feed.finish_movie(4) && !feed.finish_movie(0) && feed.finish_movie(2) && !feed.finish_movie(2));
        got = feed.after(got.through, 1);
        assert((feed.movie() == eawr::platform::LiveStoryMovie{4, "two"}) && ids(got) == "between two " && got.through == 4);
        assert(feed.finish_movie(4) && !feed.movie());
        assert(ids(feed.after(got.through, 1)) == "after " && feed.after(5, 1).events.empty());

        // #11397: a movie that follows another one's end does not hold the galaxy, whatever plays before it.
        const auto numbered = [](const std::string& name, const std::string& number, const std::string& holds) {
            return st::PresentationEvent{7, st::ConsumerRequest{Consumer::movie, std::string(st::full_movie_request), {name, number, holds}}};
        };
        eawr::platform::LiveStoryFeed chain;
        chain.play_movies(true);
        assert(!chain.movie_holds() && !chain.plays(5));
        batch = {numbered("first", "5", "1"), numbered("second", "9", "0")};
        chain.publish(batch, none);
        assert((chain.movie() == eawr::platform::LiveStoryMovie{1, "first", 5, true}) && chain.movie_holds() && chain.plays(9));
        assert(chain.finish_movie(1) && (chain.movie() == eawr::platform::LiveStoryMovie{2, "second", 9, false}) && !chain.movie_holds());
        assert(chain.finish_movie(2) && !chain.plays(9));

        // A burst longer than the window behind a movie loses neither the movie nor the reader's resync.
        batch.push_back(movie("three"));
        for (std::size_t i = 0; i < eawr::platform::LiveStoryFeed::retention + 10; ++i) batch.push_back(text("burst"));
        feed.publish(batch, none);
        got = feed.after(5, 1);
        assert((feed.movie() == eawr::platform::LiveStoryMovie{6, "three"}) && !got.incomplete && got.events.empty() && got.through == 5);
        assert(feed.finish_movie(6) && feed.after(5, 1).incomplete && feed.after(5, 1).through == feed.through());
    }
    {
        // #10786: a reader that falls behind the bounded feed ends with the lines of one that read every row: a redrawn panel, one
        // that was removed, timed lines and lines it already showed.
        using st::Consumer;
        using Feed = eawr::platform::LiveStoryFeed;
        const auto none = [](st::Player) { return static_cast<const st::GoalsState*>(nullptr); };
        // Two clocks: a line's life counts the time drawn, its letters the wall clock (GFC-39/40). Each text is 100 letters long,
        // and one of WRAP_ is three wrapped lines of 40.
        constexpr float rate = 120.0F;
        struct Reader {
            StoryTextState view; std::uint64_t cursor{}; double last{-1.0}; unsigned resyncs{};
            std::shared_ptr<eawr::platform::LiveStoryTextWatch> watch{std::make_shared<eawr::platform::LiveStoryTextWatch>()};
            std::map<std::uint64_t, TextReveal> letters;
            void show(const double now) { // as the widget does: a known line goes on, a new one starts where it stands by now
                const auto wall = static_cast<float>(now + 10.0);
                auto before = std::exchange(letters, {});
                for (const auto& line : view.lines()) {
                    auto& reveal = letters[line.cursor];
                    if (const auto old = before.find(line.cursor); old != before.end()) reveal = old->second;
                    else {
                        const std::vector<std::size_t> lengths = line.text_id.starts_with("WRAP_") ? std::vector<std::size_t>{40, 40, 40} : std::vector<std::size_t>{100};
                        reveal.begin(lengths, line.teletype, wall, static_cast<float>(line.shown_seconds), rate);
                    }
                    reveal.advance(wall, rate);
                }
            }
            [[nodiscard]] double visible(const std::uint64_t row) const {
                double units{};
                for (const auto& line : letters.at(row).lines()) units += line.progress;
                return units;
            }
            [[nodiscard]] std::size_t letters_of(const std::string& id) const {
                for (const auto& line : view.lines()) if (line.text_id == id) return letters.at(line.cursor).visible(0);
                return 0;
            }
        };
        struct Scene {
            Feed feed; Reader steady, behind; std::vector<st::PresentationEvent> batch; double now{};
            bool drawn{true}; // off: the wall clock runs, but no drawn time passes
            static Feed::Clock::time_point at(const double seconds) {
                return Feed::Clock::time_point{} + std::chrono::duration_cast<Feed::Clock::duration>(std::chrono::duration<double>(1000.0 + seconds));
            }
            void read(Reader& reader) {
                const auto got = feed.read(reader.watch, reader.view.shown(), reader.cursor, 1, {}, at(now));
                reader.resyncs += got.incomplete;
                reader.view.read(got, reader.cursor, reader.last < 0.0 || !drawn ? 0.0 : now - reader.last);
                reader.last = now;
                reader.show(now);
            }
            void text(const std::string& id, const std::string& seconds, const bool remove = false) {
                batch.push_back({7, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {id, seconds, "", remove ? "remove" : ""}}});
            }
            void sounds(const int rows) { for (int i = 0; i < rows; ++i) batch.push_back({1, st::SoundRequest{"other rows"}}); }
            void publish() { feed.publish(batch, [](st::Player) { return static_cast<const st::GoalsState*>(nullptr); }, at(now)); }
            void panel(const std::string& prefix, const int lines, const bool show = true) {
                for (int i = 0; i < lines; ++i) { text(prefix + std::to_string(i), "", true); if (show) text(prefix + std::to_string(i), "-1"); }
            }
        };
        const auto step = [&](Scene& scene, const int frames = 1) { // the steady reader never misses a frame of 0.1 s
            for (int i = 0; i < frames; ++i) {
                do { // a long batch in parts that fit the window
                    const auto end = scene.batch.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(scene.batch.size(), 200));
                    std::vector<st::PresentationEvent> part(scene.batch.begin(), end);
                    scene.batch.erase(scene.batch.begin(), end);
                    scene.feed.publish(part, none, Scene::at(scene.now));
                    scene.read(scene.steady);
                } while (!scene.batch.empty());
                scene.now += 0.1;
            }
        };
        const auto same = [](const Scene& scene) {
            const auto& a = scene.steady.view.lines(); const auto& b = scene.behind.view.lines();
            return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](const auto& x, const auto& y) {
                // The steady reader is up to one frame off, and its letters up to one frame for each wrapped line.
                return x.text_id == y.text_id && x.cursor == y.cursor && std::abs(x.seconds_left - y.seconds_left) < 0.15
                    && std::abs(scene.steady.visible(x.cursor) - scene.behind.visible(y.cursor)) < 3.0 * 0.1 * rate + 0.5; });
        };
        const auto catch_up = [&](Scene& scene) {
            const auto before = scene.behind.resyncs;
            scene.read(scene.behind);
            assert(scene.behind.resyncs == before + 1 && scene.steady.resyncs == 0 && same(scene));
        };
        const auto shows = [](const Scene& scene, const std::string& id) {
            const auto& lines = scene.behind.view.lines();
            return std::any_of(lines.begin(), lines.end(), [&](const auto& line) { return line.text_id == id; });
        };

        Scene scene;
        scene.panel("PLANET_A_", 100); scene.text("KEPT", "-1"); scene.text("RUNS_OUT", "3"); scene.text("GOES_ON", "60");
        step(scene); scene.read(scene.behind);
        assert(scene.behind.resyncs == 0 && scene.behind.view.lines().size() == 103 && same(scene));
        const auto identity = [&](const std::string& id) {
            for (const auto& line : scene.behind.view.lines()) if (line.text_id == id) return line.identity;
            return std::uint64_t{};
        };
        const auto kept = identity("KEPT"), goes_on = identity("GOES_ON"), redrawn = identity("PLANET_A_0");
        // Two redraws of the panel between two reads, one timed line that starts and ends in the gap, and one that is still up.
        scene.panel("PLANET_A_", 100); scene.text("MISSED", "1"); scene.text("HALF_WAY", "10");
        step(scene, 30);
        scene.panel("PLANET_A_", 99);
        step(scene, 20);
        catch_up(scene);
        assert(scene.behind.view.lines().size() == 103 && !shows(scene, "RUNS_OUT") && !shows(scene, "MISSED") && shows(scene, "HALF_WAY"));
        assert(identity("KEPT") == kept && identity("GOES_ON") == goes_on); // what it already showed does not start again
        assert(identity("PLANET_A_0") != redrawn);
        assert(scene.behind.letters_of("PLANET_A_0") == 100); // up for two seconds: the steady reader has shown it all
        // The panel makes way for another one, and that one goes too.
        scene.panel("PLANET_A_", 100, false); scene.panel("PLANET_B_", 90); step(scene, 2);
        catch_up(scene);
        assert(!shows(scene, "PLANET_A_0") && shows(scene, "PLANET_B_89"));
        scene.panel("PLANET_B_", 90, false); for (int i = 0; i < 300; ++i) scene.text("ABSENT", "", true);
        step(scene, 2);
        catch_up(scene);
        assert(scene.behind.view.lines().size() == 3 && shows(scene, "KEPT"));
        // #13363: 200 lines at once cost none of the older ones its place.
        scene.panel("LONG_", 200); step(scene);
        catch_up(scene);
        assert(scene.behind.view.lines().size() == 203 && shows(scene, "LONG_0") && identity("KEPT") == kept && identity("GOES_ON") == goes_on);
        scene.batch.push_back({7, st::ConsumerRequest{Consumer::text, "Remove_All_Text", {}}}); scene.panel("AFTER_", 2);
        scene.sounds(300); // an overflow without text
        step(scene);
        catch_up(scene);
        assert(scene.behind.view.lines().size() == 2);
        // After the resync ordinary rows apply again.
        scene.text("AFTER_0", "", true); step(scene); scene.read(scene.behind);
        assert(same(scene) && scene.behind.view.lines().size() == 1);
        // A reader that joins late gets every line that no row took off. Its display has drawn nothing yet, so a timed one has its
        // whole life, as for a late reader whose rows are all still in the window; the letters are long there.
        scene.text("OLD", "2"); step(scene, 50);
        scene.behind = {};
        scene.read(scene.behind);
        assert(scene.behind.resyncs == 1 && scene.behind.view.lines().size() == 2 && shows(scene, "AFTER_1"));
        assert(scene.behind.view.lines().back().text_id == "OLD" && scene.behind.view.lines().back().seconds_left == 2.0
            && scene.behind.letters_of("OLD") == 100);
        // An unknown seat gets no text either way; every known one gets the text of all plots (they belong to player 7 here).
        const auto unknown = scene.feed.after(0, std::nullopt);
        assert(unknown.incomplete && unknown.events.empty() && unknown.text_lines.empty());
        for (const st::Player seat : {1U, 2U, 7U}) assert(scene.feed.after(0, seat).text_lines.size() == 2);

        // A timed line that ran out leaves a permanent one its place.
        Scene cap;
        for (int i = 0; i < 127; ++i) cap.text("P" + std::to_string(i), "-1");
        cap.publish(); cap.read(cap.steady); cap.read(cap.behind);
        cap.now = 0.5; cap.text("T", "0.25");
        cap.publish(); cap.read(cap.steady); cap.read(cap.behind);
        assert(cap.steady.view.lines().size() == 127 && cap.behind.view.lines().size() == 127);
        cap.now = 0.55; cap.text("K", "-1");
        cap.publish(); cap.read(cap.steady);
        cap.sounds(256); cap.publish(); cap.read(cap.steady);
        catch_up(cap);
        assert(cap.behind.view.lines().size() == 128 && shows(cap, "P0") && shows(cap, "K") && !shows(cap, "T"));
        // Lines that ran out never put out one that is up, however many there were: through ordinary reads, and for a reader that
        // read only the first line, or none, before the feed overflowed. The feed forgets a line whose time is over first.
        for (const bool knows_it : {false, true}) for (const int others : {128, 1100}) {
            Scene brief;
            brief.publish(); brief.read(brief.steady); brief.read(brief.behind);
            brief.text("L", "600"); step(brief);
            if (knows_it) brief.read(brief.behind);
            for (int i = 0; i < others; ++i) {
                brief.text("SHORT_" + std::to_string(i), "0.05");
                if (others == 128 || i % 50 == 49) step(brief);
                assert(brief.steady.view.lines().size() == 1);
            }
            brief.sounds(256); step(brief);
            assert(brief.feed.after(0, 1).text_lines.size() == std::min<std::size_t>(static_cast<std::size_t>(others) + 1, Feed::timed_text_retention));
            catch_up(brief);
            assert(brief.behind.view.lines().size() == 1 && shows(brief, "L"));
        }
        // #13363: more lines on a busy display, over an overflow. Every older line is still up, before and after the others go.
        Scene mixed;
        for (int i = 0; i < 100; ++i) mixed.text("P" + std::to_string(i), "-1");
        mixed.publish(); mixed.read(mixed.steady); mixed.read(mixed.behind);
        for (int i = 0; i < 60; ++i) mixed.text("TIMED_" + std::to_string(i), "60");
        mixed.sounds(256); step(mixed); catch_up(mixed);
        assert(mixed.behind.view.lines().size() == 160 && shows(mixed, "P0") && shows(mixed, "TIMED_59"));
        for (int i = 0; i < 10; ++i) mixed.text("TIMED_" + std::to_string(i), "", true);
        mixed.sounds(256); step(mixed); catch_up(mixed);
        assert(mixed.behind.view.lines().size() == 150 && shows(mixed, "P0"));
        // One short line, and one that stays until it is removed again, both inside a gap and read by the steady reader only.
        for (const char* seconds : {"0.05", "-1"}) {
            mixed.text("GUEST", seconds); step(mixed);
            assert(mixed.steady.view.lines().size() == (seconds[0] == '-' ? 151U : 150U));
            mixed.text("GUEST", "", true); mixed.sounds(256); step(mixed); catch_up(mixed);
            assert(mixed.behind.view.lines().size() == 150 && shows(mixed, "P0"));
        }

        // At the safety cap the oldest line that stays goes, for both readers, and does not come back when a later one is removed.
        // Timed lines do not count there. Of those the one with the least time left makes room.
        Scene limit;
        constexpr int most = static_cast<int>(StoryTextState::max_lines);
        for (int i = 0; i < most; ++i) limit.text("P" + std::to_string(i), "-1");
        step(limit); catch_up(limit);
        assert(limit.behind.view.lines().size() == StoryTextState::max_lines);
        limit.text("GUEST", "-1"); limit.text("GUEST", "", true); limit.sounds(256); step(limit); catch_up(limit);
        assert(limit.behind.view.lines().size() == StoryTextState::max_lines - 1 && !shows(limit, "P0") && shows(limit, "P1"));
        for (int i = 0; i < most; ++i) limit.text("TIMED_" + std::to_string(i), i == 500 ? "30" : "60");
        step(limit); catch_up(limit);
        assert(limit.behind.view.lines().size() == 2 * StoryTextState::max_lines - 1 && shows(limit, "P1") && shows(limit, "TIMED_500"));
        limit.text("GUEST", "60"); limit.sounds(256); step(limit); catch_up(limit);
        assert(limit.behind.view.lines().size() == 2 * StoryTextState::max_lines - 1 && shows(limit, "P1") && shows(limit, "TIMED_0")
            && !shows(limit, "TIMED_500") && shows(limit, "GUEST"));

        // The full record of timed lines forgets one that is still up. A display keeps it all the same over an overflow, and loses
        // it when a lost row really took it off. The record is filled by one burst, or by nine batches without an overflow.
        enum class Lost { sounds, removal, replacement, all, removal_later };
        for (const bool batches : {false, true})
            for (const auto lost : {Lost::sounds, Lost::removal, Lost::replacement, Lost::all, Lost::removal_later}) {
                Scene full;
                const auto both = [&] { full.read(full.steady); full.read(full.behind); };
                full.publish(); both();
                int next = 0;
                const auto ended = [&](const int lines, const int life) {
                    full.now += life;
                    for (int i = 0; i < lines; ++i) full.text("ENDED_" + std::to_string(next++), std::to_string(life));
                    full.publish(); both();
                    assert(full.steady.view.lines().empty() && full.behind.view.lines().empty());
                };
                if (batches) for (const int life : {256, 128, 64, 32, 16, 8, 4, 2, 1}) ended(life == 1 ? 111 : 114, life);
                else ended(1023, 1);
                assert(full.behind.resyncs == (batches ? 0U : 1U));
                const double start = full.now;
                full.now = start + 0.125; full.text("L", "0.5"); full.publish(); both();
                full.now = start + 0.25; full.text("M", "1"); full.publish(); both();
                const auto record = full.feed.after(0, 1).text_lines;
                assert(record.size() == Feed::timed_text_retention && std::none_of(record.begin(), record.end(), [](const auto& line) {
                    return std::get<st::ConsumerRequest>(line.row.event.payload).parameters.front() == "L"; }));
                const auto rows_of = [](const Reader& reader) {
                    std::string all;
                    for (const auto& line : reader.view.lines()) all += line.text_id + "=" + std::to_string(line.seconds_left) + "@" + std::to_string(line.cursor) + " ";
                    return all;
                };
                const auto before = full.behind.view.lines();
                assert(before.size() == 2 && before[0].text_id == "L" && before[0].seconds_left == 0.25 && before[1].seconds_left == 0.875);
                if (lost == Lost::removal) full.text("L", "", true);
                if (lost == Lost::replacement) full.text("L", "2");
                if (lost == Lost::all) full.batch.push_back({7, st::ConsumerRequest{Consumer::text, "Remove_All_Text", {}}});
                full.publish(); full.read(full.steady);
                const auto overflow = [&] {
                    const auto resyncs = full.behind.resyncs;
                    full.sounds(256); full.publish(); full.read(full.steady);
                    full.sounds(1); full.publish(); both();
                    assert(full.behind.resyncs == resyncs + 1 && rows_of(full.behind) == rows_of(full.steady));
                };
                overflow();
                const auto& lines = full.behind.view.lines();
                if (lost == Lost::sounds || lost == Lost::removal_later) {
                    assert(lines.size() == 2 && lines[0].identity == before[0].identity && lines[0].seconds_left == 0.25);
                    overflow(); // once more: it still stands
                    assert(lines.size() == 2 && lines[0].identity == before[0].identity);
                }
                if (lost == Lost::removal_later) { full.text("L", "", true); full.publish(); full.read(full.steady); overflow(); }
                if (lost == Lost::removal || lost == Lost::removal_later) assert(lines.size() == 1 && lines[0].text_id == "M");
                if (lost == Lost::replacement) assert(lines.size() == 2 && lines[1].text_id == "L" && lines[1].seconds_left == 2.0);
                if (lost == Lost::all) assert(lines.empty());
            }
        // A seat without a view gets no text, but its own lines stay until a row takes them off.
        Scene seat;
        seat.text("A", "-1"); seat.text("B", "-1"); seat.publish(); seat.read(seat.behind);
        seat.text("B", "", true); seat.sounds(256); seat.publish();
        const auto blind = seat.feed.read(seat.behind.watch, seat.behind.view.shown(), seat.behind.cursor, std::nullopt);
        assert(blind.incomplete && blind.events.empty() && blind.text_lines.empty() && blind.standing_text == std::vector<std::uint64_t>{1});

        // A line is charged the whole time drawn since the last read, also when it came at the end of it: one unrelated row more,
        // so an overflow, does not change that.
        for (const int sounds : {255, 256}) for (const bool outlives : {false, true}) {
            Scene frame;
            frame.publish(); frame.read(frame.steady); frame.read(frame.behind);
            frame.now = 0.5; frame.text("T", outlives ? "0.75" : "0.25"); frame.publish(); frame.read(frame.steady);
            frame.sounds(sounds); frame.publish(); frame.read(frame.steady); frame.read(frame.behind);
            assert(frame.behind.resyncs == (sounds == 256 ? 1U : 0U) && frame.steady.resyncs == 0 && same(frame));
            assert(frame.behind.view.lines().size() == (outlives ? 1U : 0U));
            if (outlives) assert(frame.behind.view.lines()[0].seconds_left == 0.25 && frame.behind.letters_of("T") == 0);
        }

        // The life counts the time drawn, the letters the wall clock. Without drawn time a line of 0.25 s is alive after 0.25 s.
        Scene still;
        still.drawn = false;
        still.publish(); still.read(still.behind);
        still.text("SHORT", "0.25"); still.publish(); still.read(still.steady);
        still.sounds(256); still.publish();
        still.now = 0.25; still.read(still.steady);
        catch_up(still);
        assert(shows(still, "SHORT") && still.behind.view.lines()[0].seconds_left == 0.25);
        assert(still.steady.letters_of("SHORT") == 30 && still.behind.letters_of("SHORT") == 30);
        // And the letters of a line that is new to the reader start where the other reader's stand.
        Scene late;
        late.publish(); late.read(late.behind);
        late.text("ONE_SECOND", "1"); late.text("WRAP_1", "-1"); late.publish(); late.read(late.steady);
        late.sounds(256); late.publish();
        for (int frame = 1; frame <= 6; ++frame) { late.now = 0.125 * frame; late.read(late.steady); }
        catch_up(late);
        assert(late.steady.letters_of("ONE_SECOND") == 90 && late.behind.letters_of("ONE_SECOND") == 90);
        assert(std::abs(late.behind.view.lines()[0].seconds_left - 0.25) < 0.001);
        assert(late.behind.visible(late.behind.view.lines()[1].cursor) == 90.0); // 40, 40 and 10 of the three wrapped lines
        late.now = 0.8; late.read(late.steady); late.read(late.behind);
        assert(late.behind.letters_of("ONE_SECOND") == 96 && late.steady.letters_of("ONE_SECOND") == 96);

        // Behind a full-screen movie nobody sees a line: its life and its letters start when the movie ends.
        Scene film;
        film.feed.play_movies(true);
        film.batch.push_back({7, st::ConsumerRequest{Consumer::movie, std::string(st::full_movie_request), {"intro"}}});
        film.text("TIMED", "5"); film.panel("PANEL_", 128 + 10); film.text("TIMED", "5");
        film.publish(); film.read(film.behind);
        film.now = 60.0; film.read(film.behind);
        assert(film.behind.resyncs == 0 && film.behind.view.lines().empty() && film.feed.after(0, 1, {}, Scene::at(film.now)).text_lines.empty());
        assert(film.feed.finish_movie(1, Scene::at(film.now)));
        film.now = 60.5; film.read(film.behind);
        const auto& last = film.behind.view.lines().back();
        assert(film.behind.resyncs == 1 && film.behind.view.lines().size() == 139 && last.text_id == "TIMED"
            && std::abs(last.seconds_left - 4.5) < 0.01 && film.behind.letters_of("TIMED") == 60);
    }
    {
        // SCREEN_TEXT: defaults, until-removed, the removal form, colour and style, and the bound.
        using st::Consumer;
        StoryTextState view;
        const auto text = [&](std::vector<std::string> parameters) {
            return view.apply({1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", std::move(parameters)}});
        };
        assert(text({"TEXT_A", "", "", "", "", "", ""}) && view.lines().size() == 1 && view.lines()[0].seconds_left == 5.0 && view.lines()[0].teletype);
        const auto first_identity = view.lines()[0].identity;
        assert(text({"TEXT_A", "", "", "", "", "", ""}) && view.lines().size() == 1 && view.lines()[0].identity != first_identity);
        assert(text({"TEXT_B", "-1", "", "", "0", "1 0.5 0", "Hint"}) && view.lines()[1].seconds_left < 0.0 && !view.lines()[1].teletype
            && view.lines()[1].colour && (*view.lines()[1].colour)[1] == 0.5F && view.lines()[1].style == StoryTextState::Style::hint);
        assert(text({"TEXT_C", "2", "", "", "", "1 2", "task"}) && !view.lines()[2].colour && view.lines()[2].style == StoryTextState::Style::task);
        view.advance(2.5);
        assert(view.lines().size() == 2 && view.lines()[0].text_id == "TEXT_A" && view.lines()[1].seconds_left < 0.0); // C ended, B stays
        view.advance(10.0);
        assert(view.lines().size() == 1 && view.lines()[0].text_id == "TEXT_B");
        // WST-48: a time that is no number (a script's nil) or is zero never shows a line, and still replaces the old one;
        // only -1 is kept, and a leading number counts.
        assert(text({"TEXT_NIL", "nil"}) && text({"TEXT_ZERO", "0"}) && text({"TEXT_MINUS", "-2"}) && view.lines().size() == 1);
        assert(text({"TEXT_B", "nil"}) && view.lines().empty());
        assert(text({"TEXT_D", "3s", "", "", "nil"}) && view.lines()[0].seconds_left == 3.0 && !view.lines()[0].teletype);
        assert(text({"TEXT_D", "", "", "remove"}) && view.lines().empty());
        assert(text({"TEXT_B", "", "", "remove", "", "", ""}) && view.lines().empty()); // the removal form shows nothing
        assert(text({"", "3"}) && view.lines().empty()); // no text id: nothing
        // #13363: in a battle too, a short line costs no older one its place; only the safety cap does, for a line that stays.
        for (int i = 0; i < 200; ++i) text({"TEXT_" + std::to_string(i), "-1"});
        assert(text({"SHORT", "1"}) && view.lines().size() == 201);
        view.advance(1.0);
        assert(view.lines().size() == 200 && view.lines()[0].text_id == "TEXT_0");
        for (std::size_t i = 200; i < StoryTextState::max_lines; ++i) text({"TEXT_" + std::to_string(i), "-1"});
        assert(text({"SHORT", "1"}) && view.lines().size() == StoryTextState::max_lines + 1 && view.lines()[0].text_id == "TEXT_0");
        assert(text({"TEXT_LAST", "-1"}) && view.lines().size() == StoryTextState::max_lines + 1 && view.lines()[0].text_id == "TEXT_1");
        // #10786: a battle uses this state without a feed. Lines that ran out never put out one that is up.
        view = StoryTextState{};
        assert(text({"L", "60"}));
        for (int i = 0; i < 128; ++i) {
            assert(text({"SHORT_" + std::to_string(i), "0.05"}) && view.lines().size() == 2);
            view.advance(0.1);
        }
        assert(view.lines().size() == 1 && view.lines()[0].text_id == "L" && std::abs(view.lines()[0].seconds_left - 47.2) < 0.001);
        assert(!view.apply({1, st::ConsumerRequest{Consumer::gui, "FLASH_GUI", {"b"}}}) && !view.apply({1, st::SoundRequest{"x"}}));
    }
    {
        // OPC-17: Remove_All_Text takes every screen text line off, timed or kept until removed; the objective list stays, and a
        // later line shows.
        using st::Consumer;
        st::Goals goals(1); st::FakePresentationSink sink;
        StoryTextState view;
        assert(goals.apply(st::ObjectiveReward{st::ObjectiveAction::add, {}, {"TEXT_GOAL", false, 0, st::ObjectiveStatus::incomplete}, true}, sink));
        for (const auto& event : sink.events) assert(view.apply(event));
        assert(view.apply({1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_TIMED", "5"}}}));
        assert(view.apply({1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_KEPT", "-1"}}}) && view.lines().size() == 2);
        assert(view.apply({1, st::ConsumerRequest{Consumer::text, "Remove_All_Text", {}}}) && view.lines().empty());
        assert(view.objectives().size() == 1 && view.objectives()[0].text_id == "TEXT_GOAL");
        assert(view.apply({1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_AFTER", "-1"}}}) && view.lines().size() == 1
            && view.lines()[0].text_id == "TEXT_AFTER");
        assert(!view.apply({1, st::ConsumerRequest{Consumer::gui, "Remove_All_Text", {}}}) && view.lines().size() == 1);
    }
    {
        // WST-48 position 3 (#8878, Halo's "Morale Percentage: %s/100"): the line keeps the object type, and the text's %s takes
        // that type's Text_ID text, else its key, else the type name; a line without a variable is unchanged.
        using st::Consumer;
        StoryTextState view;
        assert(view.apply({1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_LEVEL", "-1", "50", "", "", "", ""}}})
            && view.lines().size() == 1 && view.lines()[0].variable == "50");
        assert(view.apply({1, st::ConsumerRequest{Consumer::text, "SCREEN_TEXT", {"TEXT_PLAIN", "-1"}}}) && view.lines()[1].variable.empty());
        const auto type_ids = [](std::string_view type) -> std::optional<std::string> {
            if (type == "50") return std::string("\t 50 ");
            if (type == "KEYED") return std::string(" TEXT_KEYED ");
            if (type == "NOID") return std::nullopt;
            return std::nullopt;
        };
        const auto database = [](std::string_view key) {
            return key == "TEXT_KEYED" ? std::string("Keyed name") : std::string{};
        };
        assert(story_text_variable_text("50", type_ids, database) == "50"); // a key with no entry shows as itself
        assert(story_text_variable_text("KEYED", type_ids, database) == "Keyed name");
        assert(story_text_variable_text("NOID", type_ids, database) == "NOID" && story_text_variable_text("GONE", type_ids, database) == "GONE");
        assert(story_text_fill("Morale Percentage: %s/100", "50") == "Morale Percentage: 50/100");
        assert(story_text_fill("Level %ls of %s", "7") == "Level 7 of %s"); // one variable, the first conversion
        assert(story_text_fill("No placeholder", "50") == "No placeholder" && story_text_fill("Rate %s", "") == "Rate %s");
        // The galaxy's and a story battle's widget show a line through story_text_shown: the id resolved, then the %s filled.
        const auto lines = [](const std::string& id) {
            return id == "TEXT_SPOTTED" ? std::string("%s spotted") : id == "TEXT_PLAIN" ? std::string("Plain") : id;
        };
        assert(story_text_shown("TEXT_SPOTTED", "KEYED", lines, type_ids, database) == "Keyed name spotted");
        assert(story_text_shown("TEXT_SPOTTED", "GONE", lines, type_ids, database) == "GONE spotted");
        assert(story_text_shown("TEXT_SPOTTED", "", lines, type_ids, database) == "%s spotted");
        assert(story_text_shown("TEXT_PLAIN", "KEYED", lines, type_ids, database) == "Plain");
    }
    {
        // #6291 (GCT-07): the player's cinematic tour asks for the bands over half a second and for the GUI to be hidden;
        // it ends them again unless a story script still wants them.
        StoryHudState view;
        assert(!view.letterbox_on() && !view.tour_on());
        view.set_tour(true);
        assert(view.letterbox_on() && view.letterbox_visible() && view.tour_on() && view.letterbox_progress() == 0.0F);
        view.advance(0.25);
        assert(view.letterbox_progress() > 0.45F && view.letterbox_progress() < 0.55F);
        view.advance(0.25);
        assert(view.letterbox_progress() == 1.0F);
        view.set_tour(false);
        assert(!view.letterbox_on() && view.letterbox_visible()); // the bands are still sliding out
        view.advance(0.5);
        assert(!view.letterbox_visible());
        view.set_tour(true);
        view.apply(st::ConsumerRequest{st::Consumer::camera, "LETTER_BOX_IN", {"0"}});
        view.set_tour(false);
        assert(view.letterbox_on()); // a story script's request outlives the tour
    }
    {
        // WGP-207: rows down from the top-left corner over one backing panel; at 1024x768 one reference unit is one pixel.
        using eawr::viewer::galactic::story_text_placement;
        const eawr::viewer::galactic::StoryTextMetrics metrics{11.0, 512.0};
        const auto none = story_text_placement(metrics, 1.0, 1024.0, false, 0);
        assert(none.back_height == 0.0 && none.wrap == 503.0 && none.left == 5.0 && none.first_centre == 10.5);
        const auto two = story_text_placement(metrics, 1.0, 1024.0, false, 2);
        assert(two.step == 11.0 && two.back_left == 3.0 && two.back_width == 517.0 && two.back_height == 26.0 && two.back_top == 2.5);
        // A cinematic spans the screen; a larger window scales every reference distance.
        const auto wide = story_text_placement(metrics, 1080.0 / 768.0, 1920.0, true, 1);
        assert(wide.back_width == 1920.0 && wide.wrap > 1900.0 && wide.step > 15.4 && wide.step < 15.5 && wide.left == 7.0);
        assert(story_text_placement(metrics, 0.0, 1024.0, false, 3).back_height == 0.0); // no screen: nothing
        // The text component's Text_Offset (y up) moves the rows and not the panel, in the same units at every resolution.
        const eawr::viewer::galactic::StoryTextMetrics shifted{11.0, 512.0, 4.0, -32.0};
        const auto moved = story_text_placement(shifted, 0.9375, 1280.0, false, 2);
        assert(moved.left == 8.0 && moved.first_centre == 39.5 && moved.step == 11.0 * 0.9375);
        assert(moved.back_top == story_text_placement(metrics, 0.9375, 1280.0, false, 2).back_top);
        assert(story_text_placement(shifted, 1.40625, 1920.0, false, 0).first_centre == 59.5);
    }
    {
        // WGP-210: rows end at the last space before the limit; a row with no space ends one short of it.
        using eawr::viewer::galactic::wrap_objective_text;
        const std::u16string first = u"1. Aaaaa Bbbbbb Ccccccccccc Ddddddd"; // 35 units
        const auto two = wrap_objective_text(first + u" eeee fffffff.", 40, 1280.0);
        assert(two.size() == 2 && two[0] == first && two[1] == u"eeee fffffff.");
        const auto solid = wrap_objective_text(std::u16string(45, u'x'), 40, 1280.0);
        assert(solid.size() == 2 && solid[0].size() == 39 && solid[1].size() == 6);
        assert(wrap_objective_text(u"short", 40, 1280.0).size() == 1 && wrap_objective_text(u"", 40, 1280.0).empty());
        assert(wrap_objective_text(std::u16string(1025, u'x'), 40, 1280.0).empty());
        assert(wrap_objective_text(std::u16string(39, u'x'), 40, 800.0).size() == 2); // 95% of the limit on an 800-pixel screen
    }
    {
        // WGP-209/211: the stock components' numbers at 1280x720 (0.9375 pixels a unit) with two failed objectives of two and
        // three rows and an open one of one row, as a retail capture of the Underworld story's Mandalore piracy mission
        // shows them: the panel from x 1012 to 1262 and y 573 to 688, the header's centre at y 583, the first row at 604.
        using namespace eawr::viewer::galactic;
        const ObjectivePanelMetrics metrics{530.0, -350.0, 266.0, 5.0, 2.0, 18.0, 5.0, 16.0, 40, 16.0};
        using Status = eawr::sim::galactic::story::ObjectiveStatus;
        std::vector<ObjectivePanelRow> rows{
            {1, Status::failed, false, u"Aaaaa Bbbbbb Ccccccccccc Ddddddd eeee fffffff."},
            {2, Status::failed, false, u"Aaaa bbb Ccccccccccc Cccc Dddddd ooo oo hhhhhh bb ccccccccc ddd Eeeee Fffffff."},
            {3, Status::incomplete, false, u"Gggggg hhh Iiiiiiiiiii Jjjj Kkkkkk."}};
        const auto panel = objective_panel_placement(metrics, rows, u"Info", u"Objectives", 720.0 / 768.0, 1280.0, 720.0);
        assert(panel.back_left == 1012.1875 && panel.back_top == 572.8125 && panel.back_width == 249.375 && panel.back_height == 115.3125);
        using Kind = ObjectivePanelItem::Kind;
        assert(panel.items.size() == 10); // header, divider, two icons, six rows
        assert(panel.items[0].kind == Kind::header && panel.items[0].x == 1024.375 && panel.items[0].y == 583.125);
        assert(panel.items[1].kind == Kind::divider && panel.items[1].x == 1136.875 && panel.items[1].y == 593.90625);
        assert(panel.items[2].kind == Kind::failed_icon && panel.items[2].x == 1024.375 && panel.items[2].y == 603.75);
        assert(panel.items[3].kind == Kind::text && panel.items[3].x == 1031.875 && panel.items[3].y == 603.75
            && panel.items[3].text == u"1. Aaaaa Bbbbbb Ccccccccccc Ddddddd" && panel.items[3].tone == ObjectivePanelItem::Tone::failed);
        assert(panel.items[9].text == u"3. Gggggg hhh Iiiiiiiiiii Jjjj Kkkkkk." && panel.items[9].tone == ObjectivePanelItem::Tone::normal
            && panel.items[9].y == 603.75 + 5.0 * 15.0);
        // A suggestion objective opens a battle-info section above, numbered by its place in the list; a complete objective
        // shows the check box in the text's second colour.
        rows[0].suggestion = true;
        rows[2].status = Status::complete;
        const auto both = objective_panel_placement(metrics, rows, u"Info", u"Objectives", 720.0 / 768.0, 1280.0, 720.0);
        assert(both.items[0].text == u"Info" && both.items[1].kind == Kind::divider);
        assert(both.items[2].text == u"1. Aaaaa Bbbbbb Ccccccccccc Ddddddd" && both.items[2].tone == ObjectivePanelItem::Tone::normal);
        const auto header = std::find_if(both.items.begin() + 1, both.items.end(), [](const auto& item) { return item.kind == Kind::header; });
        assert(header != both.items.end() && header->text == u"Objectives");
        assert(both.items.back().tone == ObjectivePanelItem::Tone::complete && (both.items.end() - 2)->kind == Kind::complete_icon);
        assert(objective_panel_placement(metrics, {}, u"Info", u"Objectives", 1.0, 1024.0, 768.0).items.empty());
    }
    {
        // WGP-208: the style word picks the game constants' colour, an authored colour replaces it, nothing gives none.
        using eawr::viewer::galactic::StoryTextColours;
        StoryTextColours colours;
        colours.speech = StoryTextColours::Rgb{255, 255, 255};
        colours.task = StoryTextColours::Rgb{109, 247, 255};
        StoryTextState::Line line;
        assert(colours.of(line) == colours.speech);
        line.style = StoryTextState::Style::task;
        assert(colours.of(line) == colours.task);
        line.style = StoryTextState::Style::hint;
        assert(!colours.of(line)); // the constants have no hint colour here
        line.colour = std::array<float, 3>{10.0F, 20.0F, 300.0F};
        assert((colours.of(line) == StoryTextColours::Rgb{10, 20, 44})); // each channel keeps its low byte
        assert(StoryTextState::colour("1 2") == std::nullopt);
    }
    {
        // A dialog shell lists a button and its overlays on one bone rectangle, at equal or lower depth. The pointer reaches
        // the nearest (highest z), ties to the first in bone order. Synthetic names; another rectangle is never shadowed.
        const eawr::data::ui::ReferenceRect cell{10.0F, -20.0F, 30.0F, 8.0F};
        const eawr::data::ui::ReferenceRect next{10.0F, -50.0F, 30.0F, 8.0F};
        const eawr::data::ui::ReferenceRect narrower{10.0F, -20.0F, 29.0F, 8.0F};
        // Equal depth: the first listed answers.
        assert((story_pick_shadowed({{"item_a", cell, 7.0F, 7.0F}, {"off_item_a", cell, 7.0F, 7.0F},
            {"on_item_a", cell, 7.0F, 7.0F}, {"item_b", next, 7.0F, 7.0F}, {"slim", narrower, 7.0F, 7.0F}})
            == std::set<std::string>{"off_item_a", "on_item_a"}));
        // Different depths: the nearest answers whatever the listing order.
        assert((story_pick_shadowed({{"item_a", cell, 2.78F, 2.78F}, {"off_item_a", cell, 0.76F, 0.76F},
            {"on_item_a", cell, 2.33F, 2.33F}}) == std::set<std::string>{"off_item_a", "on_item_a"}));
        assert((story_pick_shadowed({{"overlay_a", cell, 1.0F, 1.0F}, {"item_a", cell, 3.0F, 3.0F}})
            == std::set<std::string>{"overlay_a"}));
        assert(story_pick_shadowed({}).empty());
        assert(story_pick_shadowed({{"only", cell, 0.0F, 0.0F}}).empty());
    }
    return 0;
}
