#include "eawr/presentation/ui/battle_colorization.hpp"

#include <cstdlib>
#include <iostream>

int main() {
    namespace ui = eawr::presentation::ui;
    // A skirmish colorizes; a campaign battle and the main-menu attract battle (#8554, MAT-11) do not.
    static_assert(ui::battle_colorization_enabled(false, false));
    static_assert(!ui::battle_colorization_enabled(true, false));
    static_assert(!ui::battle_colorization_enabled(false, true));
    static_assert(!ui::battle_colorization_enabled(true, true));
    const bool ok = ui::battle_colorization_enabled(false, false) && !ui::battle_colorization_enabled(false, true);
    if (!ok) std::cerr << "battle colorization failed\n";
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
