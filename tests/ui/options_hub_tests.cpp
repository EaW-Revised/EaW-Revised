// ST-N2: the entries added to the Options hub, over dialogs that do and do not author them (legacy #11246).

#include "eawr/data/ui/dialog_script.hpp"
#include "eawr/presentation/ui/options_hub.hpp"

#include "ui_test_support.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace eawr;
using data::ui::RcRect;
using presentation::ui::OptionsHub;

void expect(const bool condition, const std::string& message) {
    test::ui::expect(condition, message.c_str());
}

struct Row {
    std::string_view id;
    std::string_view text;
    RcRect rect;
};

data::ui::Dialog dialog_of(const RcRect rect, const std::vector<Row>& rows) {
    data::ui::Dialog dialog;
    dialog.rect = rect;
    std::int64_t id = 100;
    for (const Row& row : rows) {
        data::ui::DialogControl control;
        control.statement = "PUSHBUTTON";
        control.id_name = row.id;
        control.id = id++;
        control.text = row.text;
        control.rect = row.rect;
        control.style = {"WS_TABSTOP"};
        dialog.controls.push_back(control);
    }
    return dialog;
}

void expect_rows(const data::ui::Dialog& dialog, const std::vector<Row>& rows, const std::string& label) {
    expect(dialog.controls.size() == rows.size(), label + ": control count");
    if (dialog.controls.size() != rows.size()) return;
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto& control = dialog.controls[index];
        const std::string row = label + ": " + std::string(rows[index].id);
        expect(control.id_name == rows[index].id, row + " order, found " + control.id_name);
        expect(control.text == rows[index].text, row + " caption");
        expect(control.rect == rows[index].rect, row + " rectangle");
        expect(control.statement == "PUSHBUTTON" && control.style == std::vector<std::string>{"WS_TABSTOP"},
               row + " keeps the loaded button's style");
    }
}

} // namespace

void options_hub_contracts() {
    constexpr RcRect audio{200, 500, 120, 22};
    constexpr RcRect network{200, 540, 120, 22};
    constexpr RcRect back{200, 580, 120, 22};
    const RcRect screen{0, 0, 1024, 1024};
    {
        auto dialog = dialog_of(screen, {{"IDC_MAIN_OPTIONS_AUDIO", "Audio", audio}, {"IDC_OK_MAIN", "Back", back}});
        presentation::ui::add_options_hub_entries(dialog, OptionsHub::main_menu);
        expect_rows(dialog, {{"IDC_MAIN_OPTIONS_AUDIO", "Audio", audio}, {"IDC_MAIN_OPTIONS_NETWORK", "Network", back},
                             {"IDC_MAIN_OPTIONS_PERFORMANCE", "Performance", back},
                             {"IDC_MAIN_OPTIONS_TWEAKS", "TEXT_EAWR_TWEAKS", back}, {"IDC_OK_MAIN", "Back", back}},
                    "ST-N2 main hub without the entries");
        expect(dialog.rect == screen, "ST-N2 main hub keeps its size");
        expect(dialog.controls.size() == 5U && !dialog.controls[1].id && dialog.controls[4].id == 101,
               "ST-N2 an added entry does not take Back's number");
    }
    {
        // Back authored before Network, as a mod may list them: the authored button stays where it is.
        auto dialog = dialog_of(screen, {{"IDC_OK_MAIN", "Back", back}, {"IDC_MAIN_OPTIONS_NETWORK", "Mod network", network}});
        presentation::ui::add_options_hub_entries(dialog, OptionsHub::main_menu);
        expect_rows(dialog, {{"IDC_MAIN_OPTIONS_PERFORMANCE", "Performance", back},
                             {"IDC_MAIN_OPTIONS_TWEAKS", "TEXT_EAWR_TWEAKS", back}, {"IDC_OK_MAIN", "Back", back},
                             {"IDC_MAIN_OPTIONS_NETWORK", "Mod network", network}},
                    "ST-N2 main hub with an authored Network button");
        const auto once = dialog.controls.size();
        presentation::ui::add_options_hub_entries(dialog, OptionsHub::main_menu);
        expect(dialog.controls.size() == once, "ST-N2 a hub that has every entry gains none");
    }
    const RcRect panel{0, 0, 321, 328};
    constexpr RcRect game_back{41, 275, 239, 21};
    {
        auto dialog = dialog_of(panel, {{"IDC_IN_GAME_OPTIONS_NETWORK", "Net", network}, {"IDC_OK_IN_GAME", "Back", game_back}});
        presentation::ui::add_options_hub_entries(dialog, OptionsHub::in_game);
        expect_rows(dialog, {{"IDC_IN_GAME_OPTIONS_NETWORK", "Net", network},
                             {"IDC_IN_GAME_OPTIONS_PERFORMANCE", "Performance", game_back},
                             {"IDC_IN_GAME_OPTIONS_TWEAKS", "TEXT_EAWR_TWEAKS", game_back},
                             {"IDC_OK_IN_GAME", "Back", {41, 333, 239, 21}}},
                    "ST-N2 in-game hub without the entries");
        expect(dialog.rect == RcRect{0, 0, 321, 386}, "ST-N2 in-game hub grows by two rows");
    }
    {
        auto dialog = dialog_of(panel, {{"IDC_IN_GAME_OPTIONS_PERFORMANCE", "Mod performance", network},
                                        {"IDC_OK_IN_GAME", "Back", game_back}});
        presentation::ui::add_options_hub_entries(dialog, OptionsHub::in_game);
        expect_rows(dialog, {{"IDC_IN_GAME_OPTIONS_PERFORMANCE", "Mod performance", network},
                             {"IDC_IN_GAME_OPTIONS_TWEAKS", "TEXT_EAWR_TWEAKS", game_back},
                             {"IDC_OK_IN_GAME", "Back", {41, 304, 239, 21}}},
                    "ST-N2 in-game hub with an authored Performance button");
        expect(dialog.rect == RcRect{0, 0, 321, 357}, "ST-N2 in-game hub grows only by the row it adds");
    }
    {
        auto dialog = dialog_of(screen, {{"IDC_MAIN_OPTIONS_AUDIO", "Audio", audio}});
        presentation::ui::add_options_hub_entries(dialog, OptionsHub::main_menu);
        expect(dialog.controls.size() == 1U, "ST-N2 a hub without Back is unchanged");
    }
}
