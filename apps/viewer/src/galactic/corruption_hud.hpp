#pragma once

#include "eawr/data/ui/shell_anchors.hpp"
#include "eawr/presentation/ui/fonts.hpp"
#include "eawr/sim/galactic/snapshot.hpp"
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/texture_rect.hpp>
#include <array>
#include <map>

namespace eawr::presentation::godot_backend {
class EawrTacticalHud;
class EawrHudButton;
struct CorruptionHudState {
    data::ui::ShellAnchors anchors;
    EawrTacticalHud* panel{};
    godot::Control* blocker{};
    std::map<std::string, godot::Label*> labels;
    std::map<std::string, presentation::ui::ResolvedFont> label_faces; // WGCH-215: for the text cell of each label
    std::map<std::string, EawrHudButton*> icons;
    std::map<sim::galactic::corruption_actions::Id, std::string> briefing_keys;
    std::array<std::string, 2> satisfaction_textures; // the information hover card's complete/incomplete markers (WGCI-3)
    // WGCH-216: the choice whose encyclopedia entry the popup holds, and the menu it was built from.
    unsigned encyclopedia_slot{};
    std::shared_ptr<const sim::galactic::GalacticSnapshot> encyclopedia_publication;
    std::uint32_t encyclopedia_width{}, encyclopedia_height{};
    std::array<EawrHudButton*, 3> choices{};
    EawrHudButton* close{};
    godot::TextureRect* picture{}; // WGCH-217: the planet's live picture on i_planet_image
    std::array<std::vector<std::string>, 5> display;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> fixture, publication;
    std::optional<sim::galactic::CorruptionMenu> facts;
    std::uint32_t width{}, height{};
    bool closed{}, enabled{}, notified{};
    std::optional<sim::galactic::PlanetId> pending_notice;
    std::uint64_t rebuilds{}, choices_accepted{}, closes{}, open_notices_submitted{};
    std::optional<std::uint64_t> dismissed_preparation;
    std::optional<unsigned> accepted_slot;
    std::optional<sim::galactic::PlanetId> information_planet;
};
} // namespace eawr::presentation::godot_backend
