#pragma once

// #9404 (docs/behaviour/hud-command-bar.md HCB-79): the campaign battle's Mission Objectives panel, drawn from the
// authored objective_back / objective_header_text / objective_text components (presentation/ui/objective_panel.hpp).
// The caller supplies the localized header and the numbered objective lines; the panel owns no objective rules.

#include "ui/hud_icon_text.hpp" // the shared HUD text readout (std::function callbacks come with it)
#include "ui/kit.hpp"

#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/presentation/ui/objective_panel.hpp"

#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/font.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace eawr::presentation::godot_backend {

class EawrObjectivePanel final : public godot::Control {
    GDCLASS(EawrObjectivePanel, godot::Control)

public:
    struct Setup final {
        presentation::ui::ObjectiveStyle style;
        godot::Ref<godot::Font> header_font, line_font;
        std::function<presentation::ui::TextCell(std::int32_t)> header_cell, line_cell;
        std::function<godot::Ref<godot::Texture2D>(const std::string&)> texture;
        std::function<presentation::ui::ReferenceSpace()> space;
    };
    EawrObjectivePanel();
    void setup(Setup setup);
    // The header and the lines ("<n>. <text>" already composed by the caller); an empty list draws nothing.
    void show_objectives(std::string header, std::vector<std::string> lines);
    // Debug build: the holocron button and key toggle it.
    void set_shown(bool shown);
    [[nodiscard]] bool shown() const noexcept { return shown_; }
    // Report: the panel's last drawn screen rect (x, y, width, height), all zero when not drawn.
    [[nodiscard]] godot::Rect2 drawn_rect() const noexcept { return drawn_; }
    [[nodiscard]] const std::vector<std::string>& lines() const noexcept { return lines_; }
    [[nodiscard]] const std::string& header() const noexcept { return header_; }
    // The report: {"header", "lines", "shown", "rect": [x, y, width, height]}.
    [[nodiscard]] std::string report_json() const;

    void _draw() override;

protected:
    static void _bind_methods() {}

private:
    Setup setup_;
    std::string header_;
    std::vector<std::string> lines_;
    bool shown_{true};
    godot::Rect2 drawn_;
    godot::Color edge_{0, 0, 0, 0};
    bool edge_read_{};
    KitText header_text_;
    std::vector<std::unique_ptr<KitText>> line_texts_;
};

} // namespace eawr::presentation::godot_backend
