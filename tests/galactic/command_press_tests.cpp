#include "galactic/command_press.hpp"
#include "galactic/story_gui_properties.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <map>
#include <string>
#include <vector>

// #5857: the press path of the command-bar controls (CommandPresses), the code behind the HUD's press_command_control and
// service_forced_clicks, with recorders for the widgets. Synthetic control names only.
using namespace eawr::viewer::galactic;

namespace {
struct Recorder final : CommandPresses::Surface, CommandPresses::Effects {
    CommandPresses& presses;
    ControlStates& states;
    std::map<std::string, CommandPresses::Target> controls;
    std::vector<std::string> pressed, clicks, actions;
    std::vector<std::string> listened;
    int refreshes{};
    std::vector<std::string> nested; // a control whose action asks for another drain
    Recorder(CommandPresses& p, ControlStates& s) : presses(p), states(s) {}
    [[nodiscard]] bool story_listens(const std::string& name) const override {
        for (const auto& item : listened) if (item == name) return true;
        return false;
    }
    void raise_click(const std::string& name) override { clicks.push_back(name); }
    void action(const std::string& name) override {
        actions.push_back(name);
        if (name == "nests") presses.drain(std::vector<std::string>{"plain"}, *this, 8, [](const CommandPresses::Drop&) { assert(false); });
    }
    void refresh() override { ++refreshes; }
    [[nodiscard]] CommandPresses::Target find(std::string_view component) const override {
        const auto at = controls.find(std::string(component));
        return at == controls.end() ? CommandPresses::Target{} : at->second;
    }
    void activate(std::string_view component) override {
        pressed.emplace_back(component);
        presses.press(states, std::string(component), *this);
    }
};
} // namespace

int case_galactic_command_press_tests() {
    {
        // A human press raises the story click when a plot listens, changes the selection, runs the action and refreshes.
        CommandPresses presses;
        ControlStates states;
        states.add("heard", {"Pane"}, true, true);
        states.add("quiet", {"Pane"}, true, true);
        Recorder hud(presses, states);
        hud.listened = {"heard"};
        presses.press(states, "heard", hud);
        assert(hud.clicks == std::vector<std::string>{"heard"} && states.selected("heard") && hud.refreshes == 1);
        assert(hud.actions == std::vector<std::string>{"heard"});
        presses.press(states, "quiet", hud);
        assert(hud.clicks.size() == 1 && states.selected("quiet") && !states.selected("heard"));
        presses.press(states, "unknown", hud);
        assert(hud.clicks.size() == 1 && hud.actions.size() == 3 && hud.refreshes == 3);
    }
    {
        // A forced press runs the same press path but raises no story click and does not refresh (ControlStateRules).
        CommandPresses presses;
        ControlStates states;
        states.add("tab", {"Tabs"}, false, true);
        states.add("filter", {"Filters"}, true, true);
        Recorder hud(presses, states);
        hud.listened = {"tab", "filter"};
        hud.controls = {{"tab", {true, false, true}}, {"filter", {true, false, true}}};
        const std::vector<std::string> requests{"tab", "filter"};
        assert(presses.drain(requests, hud, 8, [](const CommandPresses::Drop&) { assert(false); }) == 2);
        assert(hud.pressed == requests && hud.clicks.empty() && hud.refreshes == 0);
        assert(states.selected("tab") && states.selected("filter"));
        assert(!presses.forced_press());
        // The same press by a human raises the click and refreshes.
        presses.press(states, "tab", hud);
        assert(hud.clicks == std::vector<std::string>{"tab"} && hud.refreshes == 1);
        // A mod-selectable rule: when forced presses are allowed to raise clicks, they do.
        ControlStateRules rules; rules.forced_press_raises_story_click = true;
        ControlStates raising(rules);
        raising.add("tab", {"Tabs"}, false, true);
        Recorder loud(presses, raising);
        loud.listened = {"tab"};
        loud.controls = {{"tab", {true, false, true}}};
        presses.drain(std::vector<std::string>{"tab"}, loud, 8, [](const CommandPresses::Drop&) { assert(false); });
        assert(loud.clicks == std::vector<std::string>{"tab"});
    }
    {
        // #5922: a production card, queue slot or help button raises the story click from its own action. A human press does, with
        // the authored name as given; a forced press on the same control (its action runs inside the drain) raises none.
        struct Card final : CommandPresses::Surface {
            CommandPresses& presses; ControlStates& states; CommandPresses::Effects& effects;
            Card(CommandPresses& p, ControlStates& s, CommandPresses::Effects& e) : presses(p), states(s), effects(e) {}
            [[nodiscard]] CommandPresses::Target find(std::string_view) const override { return {true, false, true}; }
            void activate(std::string_view component) override { presses.raise_from_action(states, std::string(component), effects); }
        };
        CommandPresses presses;
        ControlStates states;
        Recorder hud(presses, states);
        hud.listened = {"b_Create_26"};
        Card card(presses, states, hud);
        card.activate("b_Create_26"); // the human press: the button's action
        assert(hud.clicks == std::vector<std::string>{"b_Create_26"});
        card.activate("b_create_01"); // nobody listens
        assert(hud.clicks.size() == 1);
        assert(presses.drain(std::vector<std::string>{"b_Create_26"}, card, 8, [](const CommandPresses::Drop&) { assert(false); }) == 1);
        assert(hud.clicks.size() == 1); // the forced press raised nothing
        card.activate("b_Create_26"); // and the next human press does again
        assert(hud.clicks.size() == 2);
        ControlStateRules rules; rules.forced_press_raises_story_click = true;
        ControlStates raising(rules);
        Recorder loud(presses, raising);
        loud.listened = {"b_Create_26"};
        Card allowed(presses, raising, loud);
        presses.drain(std::vector<std::string>{"b_Create_26"}, allowed, 8, [](const CommandPresses::Drop&) { assert(false); });
        assert(loud.clicks == std::vector<std::string>{"b_Create_26"}); // the one rule decides, for cards as for the generic path
    }
    {
        // Absent, hidden and disabled controls and over-budget presses are dropped, each pair reported once, never an abort.
        CommandPresses presses;
        ControlStates states;
        Recorder hud(presses, states);
        hud.controls = {{"plain", {true, false, true}}, {"hidden", {true, false, false}}, {"off", {true, true, true}}};
        std::vector<CommandPresses::Drop> drops;
        const auto report = [&](const CommandPresses::Drop& drop) { drops.push_back(drop); };
        const std::vector<std::string> requests{"missing", "hidden", "off", "plain", "plain", "plain"};
        assert(presses.drain(requests, hud, 2, report) == 2);
        assert(hud.pressed == (std::vector<std::string>{"plain", "plain"}));
        assert(drops.size() == 4 && drops[0].component == "missing" && drops[1].component == "hidden" && drops[2].component == "off"
            && drops[3].component == "plain" && drops[3].reason.find("more forced clicks") != std::string::npos);
        presses.drain(requests, hud, 2, report); // the same pairs again: pressed again, reported no more
        assert(drops.size() == 4 && hud.pressed.size() == 4);
    }
    {
        // SGC-18: show, press, hide differs from show, hide, press. The surface supplies visibility
        // at each press, including the parent page. Neither hidden case may clear the selected tab.
        CommandPresses presses;
        ControlStates states;
        states.add("A", {"Choice"}, false, true);
        states.add("B", {"Choice"}, false, true);
        Recorder hud(presses, states);
        hud.listened = {"B"};
        std::vector<CommandPresses::Drop> drops;
        StoryGuiProperties page;
        const auto show = [&](bool visible) {
            page.record_shell({eawr::sim::galactic::story::Consumer::gui, "GUI_Component_Visibility",
                {"Page", visible ? "1" : "0"}});
        };
        const auto press_b = [&](bool tab_visible) {
            const bool shown = story_shell_visibility_effect(page.requests().front()).value();
            hud.controls["B"] = {true, false, shown && tab_visible};
            return presses.drain(std::vector<std::string>{"B"}, hud, 1,
                [&](const CommandPresses::Drop& drop) { drops.push_back(drop); });
        };
        states.press("A");
        show(true);
        assert(press_b(true) == 1);
        show(false);
        show(true);
        assert(states.selected_names() == std::vector<std::string>{"B"});
        states.press("A");
        show(false);
        assert(press_b(true) == 0);
        show(true);
        assert(states.selected_names() == std::vector<std::string>{"A"});
        assert(press_b(false) == 0);
        assert(states.selected_names() == std::vector<std::string>{"A"});
        assert(hud.actions == std::vector<std::string>{"B"} && hud.clicks.empty());
        assert(drops.size() == 1 && drops.front().component == "B");
    }
    {
        // A press that asks for another drain gets none: the guard is part of the press path.
        CommandPresses presses;
        ControlStates states;
        Recorder hud(presses, states);
        hud.controls = {{"nests", {true, false, true}}, {"plain", {true, false, true}}};
        presses.drain(std::vector<std::string>{"nests"}, hud, 8, [](const CommandPresses::Drop&) { assert(false); });
        assert(hud.pressed == std::vector<std::string>{"nests"});
        assert(!presses.forced_press());
    }
    return 0;
}
