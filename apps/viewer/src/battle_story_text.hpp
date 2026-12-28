#pragma once

#include "galactic/story_text_layout.hpp"
#include "galactic/story_text_state.hpp"
#include "galactic/text_reveal.hpp"
#include "ui/tactical_hud.hpp"
#include "eawr/data/xml_fwd.hpp"
#include "eawr/presentation/ui/layout.hpp"
#include "eawr/sim/galactic/story_goals.hpp"

#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace godot { class CanvasLayer; class Control; class Label; class Node; }

namespace eawr::presentation::godot_backend {

// WGP-209..212: draws the story's objective list as the command bar's objective panel under `parent` (the caller clears it).
// Shared by the battle and the galaxy map; text ids resolve through `resolve`.
void draw_objective_panel(godot::Control& parent, const TacticalHud::ObjectivePanelLook& look,
    const std::vector<sim::galactic::story::Objective>& objectives,
    const std::function<std::string(const std::string&)>& resolve, const presentation::ui::ReferenceSpace& space);

// A story battle's objectives and screen text (WST-47/48), the battle twin of the galactic StoryTextWidget: it mirrors the
// events the campaign's battle feed publishes and owns no battle state. The screen text rows follow WGP-207/208 with the
// tactical HUD's tutorial text look; the objective list is the command bar's objective panel (WGP-209..212). Text ids
// resolve through the tactical HUD's localization; a missing id shows as itself.
class BattleStoryText final {
public:
    void apply(const sim::galactic::story::PresentationEvent& event);
    // What the rows need from the battle view this frame.
    struct Frame final {
        const TacticalHud::StoryTextLook* look{}; // null: the rows are not drawn
        const TacticalHud::ObjectivePanelLook* objectives{}; // null: the objective list is not drawn
        presentation::ui::ReferenceSpace space;
        bool cinematic{};
        const viewer::galactic::StoryTextColours* colours{};
        std::optional<float> reveal_rate; // WGP-197: the game constants' Text_Reveal_Rate; none: lines show whole
        // WST-48 position 3: the catalog whose object types give the %s of a line with a text variable its authored Text_ID;
        // null, or a type without one, shows the type name.
        const data::Catalog* catalog{};
    };
    // Counts the timed lines down and redraws when the list, the lines or the frame's size changed. The overlay is built on
    // `host` once.
    void service(godot::Node& host, const TacticalHud& hud, double seconds, const Frame& frame);
    // WGP-212: the holocron button shows or hides the objective list; it starts shown. Nothing to show leaves it disabled.
    void toggle_objectives() noexcept { shown_ = !shown_; }
    [[nodiscard]] bool has_objectives() const noexcept { return !model_.objectives().empty(); }

private:
    viewer::galactic::StoryTextState model_;
    std::string drawn_;
    godot::CanvasLayer* layer_{};
    godot::Control* objectives_{};
    bool shown_{true};
    godot::Control* rows_{};
    godot::Control* back_{};
    struct RevealedText final {
        std::uint64_t identity{};
        viewer::galactic::TextReveal reveal;
        std::vector<godot::String> text;
        std::vector<godot::Label*> labels;
    };
    std::vector<RevealedText> revealed_;
    void advance_reveal(const Frame& frame, float wall_now);
};

} // namespace eawr::presentation::godot_backend
