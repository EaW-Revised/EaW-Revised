#include "ui_test_support.hpp"

#include <exception>
#include <iostream>

void layout_contracts();
void font_contracts();
void hud_contracts();
void hud_shell_contracts();
void hud_shell_animation_contracts();
void theme_contracts();
void story_summary_contracts();
void text_crawl_contracts();
void project_hud_contracts();
void options_hub_contracts();

int main() try {
    layout_contracts();
    font_contracts();
    hud_contracts();
    hud_shell_contracts();
    hud_shell_animation_contracts();
    theme_contracts();
    story_summary_contracts();
    text_crawl_contracts();
    project_hud_contracts();
    options_hub_contracts();
    if (eawr::test::ui::failures() != 0) {
        std::cerr << eawr::test::ui::failures() << " UI model contract(s) failed\n";
        return 1;
    }
    std::cout << "UI model contracts passed\n";
    return 0;
} catch (const std::exception& error) {
    // Without this an escaping exception ends the process with no output at all.
    std::cerr << "UI model contracts threw: " << error.what() << "\n";
    return 1;
}
