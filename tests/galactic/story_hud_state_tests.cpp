#include "galactic/command_control_state.hpp"
#include "galactic/story_hud_state.hpp"
#include "galactic/story_click_gate.hpp"
#include "galactic/story_gui_properties.hpp"
#include "galactic/story_text_layout.hpp"
#include "galactic/story_text_state.hpp"
#include "galactic/text_reveal.hpp"
#include "eawr/platform/live_story_feed.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <set>
#include <string>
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
        for (int i = 0; i < 200; ++i) text({"TEXT_" + std::to_string(i), "-1"});
        assert(view.lines().size() == StoryTextState::max_lines);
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
