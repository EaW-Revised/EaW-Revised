#pragma once
#include "galactic_mode.hpp"
#include "story_text_layout.hpp"
#include "story_text_state.hpp"
#include "text_reveal.hpp"
#include "ui/tactical_hud.hpp"
#include "eawr/data/ui/text_database.hpp"
#include <godot_cpp/variant/string.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace godot { class Control; class Label; }

namespace eawr::presentation::godot_backend {

// #236 PR B (WST-47, WST-48): the story's objective list and SCREEN_TEXT lines. It consumes only the session's unhashed
// story presentation feed and the text database; it owns no campaign state. The screen text rows follow WGP-207 (the
// screen's top-left corner, over the tutorial text backing, in the tutorial text component's font) and WGP-208 (the line
// colours); they are laid out again when the window changes size. The objective list is the command bar's objective panel
// (WGP-209..212), drawn as in a battle. Text ids resolve through the English text database (a missing id shows as itself);
// no speech and no text sounds.
class StoryTextWidget final {
public:
    void service(GalacticMode::State&);
    // A new or loaded session: forget the old session's list and lines but keep the one overlay (the widget builds its
    // controls once per mode, so a load never stacks a second overlay on the first).
    void reset();

private:
    void build(GalacticMode::State&);
    void redraw(GalacticMode::State&);
    viewer::galactic::StoryTextState model_;
    std::shared_ptr<platform::LiveStoryTextWatch> watch_{std::make_shared<platform::LiveStoryTextWatch>()};
    std::uint64_t cursor_{}, ticks_{};
    std::string drawn_;
    std::shared_ptr<data::ui::TextDatabase> text_;
    bool text_tried_{}; // one attempt at the text database: a missing file is not retried on every frame
    std::optional<float> reveal_rate_;
    viewer::galactic::StoryTextColours colours_;
    struct RevealedText final {
        std::uint64_t identity{};
        viewer::galactic::TextReveal reveal;
        std::vector<godot::String> text;
        std::vector<godot::Label*> labels;
    };
    std::vector<RevealedText> revealed_;
    godot::Control* root_{};
    godot::Control* back_{};
    godot::Control* rows_{};
    godot::Control* objectives_{};
    std::optional<TacticalHud::ObjectivePanelLook> objective_look_; // none: the data lacks the objective components
};
void service_story_text(GalacticMode::State&);
} // namespace eawr::presentation::godot_backend
