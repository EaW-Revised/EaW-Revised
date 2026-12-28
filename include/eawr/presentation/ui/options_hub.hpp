#pragma once

// The entries the project adds to the Options hub (ST-N2, docs/ui/ui-settings.md), engine-free.

namespace eawr::data::ui {
struct Dialog;
}

namespace eawr::presentation::ui {

enum class OptionsHub { main_menu, in_game };

// Adds Network (main menu only), Performance and Tweaks immediately before Back, each a copy of the loaded Back
// button so mod skins and resource styles apply. An entry whose id the dialog already authors is left to the
// dialog: its button opens the same page, and a second one would only repeat it. The in-game panel grows by one
// row per added entry. A dialog without a Back button is unchanged.
void add_options_hub_entries(data::ui::Dialog& dialog, OptionsHub hub);

} // namespace eawr::presentation::ui
