#pragma once
#include <string_view>

namespace eawr::viewer::galactic {
struct SaveInputProfile {
    // The key-map chords of QUICK_SAVE and QUICK_LOAD (WGS-97's observed defaults); empty for an unbound command.
    std::string_view quick_save{"F6"}, quick_load{"F5"};
};
enum class SaveInputAction { none, quick_save, quick_load };
// `chord` is the pressed key with its modifiers ("Ctrl+F6"). A shared chord goes to the lower key-map index, the save
// (KM-S5). The key map has no Meta modifier.
[[nodiscard]] inline SaveInputAction save_input_action(const SaveInputProfile& profile,
    std::string_view chord, bool pressed, bool echo, bool meta) {
    if (!pressed || echo || meta || chord.empty()) return SaveInputAction::none;
    if (chord == profile.quick_save) return SaveInputAction::quick_save;
    if (chord == profile.quick_load) return SaveInputAction::quick_load;
    return SaveInputAction::none;
}
// Whether a battle cinematic takes this input before the save layer sees it (Escape, quick save, quick load). SK-ARR-06: the
// arrival ignores every input; the retreat does the same (RP-12). A menu that is already open keeps working.
[[nodiscard]] constexpr bool cinematic_drops_input(bool arrival, bool retreat, bool menu_open) {
    return (arrival || retreat) && !menu_open;
}
} // namespace eawr::viewer::galactic
