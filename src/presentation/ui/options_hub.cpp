#include "eawr/presentation/ui/options_hub.hpp"

#include "eawr/data/ui/dialog_script.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace eawr::presentation::ui {
namespace {

[[nodiscard]] auto find_control(data::ui::Dialog& dialog, const std::string_view id) {
    return std::find_if(dialog.controls.begin(), dialog.controls.end(),
                        [id](const data::ui::DialogControl& control) { return control.id_name == id; });
}

} // namespace

void add_options_hub_entries(data::ui::Dialog& dialog, const OptionsHub hub) {
    const bool main_menu = hub == OptionsHub::main_menu;
    const std::string_view back_id = main_menu ? "IDC_OK_MAIN" : "IDC_OK_IN_GAME";
    const auto authored_back = find_control(dialog, back_id);
    if (authored_back == dialog.controls.end()) return;
    const data::ui::DialogControl button = *authored_back;

    const auto add = [&](const std::string_view id, const std::string_view caption) {
        if (find_control(dialog, id) != dialog.controls.end()) return;
        data::ui::DialogControl entry = button;
        entry.id_name = id;
        entry.id.reset();
        entry.text = caption;
        const auto back = find_control(dialog, back_id);
        if (!main_menu) {
            const int step = std::max(24, button.rect.height + 8);
            back->rect.y += step;
            dialog.rect.height += step;
        }
        dialog.controls.insert(back, std::move(entry));
    };
    // The in-game dialog authors its own Network button in the original data.
    if (main_menu) add("IDC_MAIN_OPTIONS_NETWORK", "Network");
    add(main_menu ? "IDC_MAIN_OPTIONS_PERFORMANCE" : "IDC_IN_GAME_OPTIONS_PERFORMANCE", "Performance");
    add(main_menu ? "IDC_MAIN_OPTIONS_TWEAKS" : "IDC_IN_GAME_OPTIONS_TWEAKS", "TEXT_EAWR_TWEAKS");
}

} // namespace eawr::presentation::ui
