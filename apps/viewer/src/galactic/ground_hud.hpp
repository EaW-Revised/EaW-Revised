#pragma once
#include "ground_roster.hpp"
#include "fleet_drag.hpp"
#include <godot_cpp/classes/control.hpp>
#include <godot_cpp/classes/texture_button.hpp>
#include <godot_cpp/classes/label.hpp>
#include <memory>
#include <map>

namespace eawr::presentation::godot_backend {
class EawrHudText;
// GUI-owned ground selection lifetime. WGUI-52's box threshold is separate
// from the unqualified widget-drag activation binding (WGUI-U04).
class EawrGroundInput final : public godot::Control {
    GDCLASS(EawrGroundInput, godot::Control)
public:
    EawrGroundInput();
    std::function<bool(godot::Vector2)> hit;
    std::function<void(int, godot::Vector2, bool, bool)> event;
    std::function<bool(godot::Vector2, bool)> right_event;
    std::function<std::optional<godot::Rect2>()> rectangle;
    EawrFleetDrag* drag_art{};
    bool _has_point(const godot::Vector2& point) const override;
    void _gui_input(const godot::Ref<godot::InputEvent>& input) override;
    void _notification(int what);
protected:
    static void _bind_methods() {}
};
struct GroundHudState {
    std::map<std::string, godot::TextureButton*> buttons;
    std::vector<viewer::galactic::InputWidget> widgets;
    // #4316: a roster is a scan of the whole publication, and only the focused planet's is ever read. The maps fill
    // when a roster is first asked for, from `publication` / `command_publication`, and empty at each new publication.
    mutable std::map<viewer::galactic::ObjectId, viewer::galactic::GroundRoster> rosters;
    // #3931: launch/land gating reads rosters built from the truth publication; equals rosters when the reveal is off.
    mutable std::map<viewer::galactic::ObjectId, viewer::galactic::GroundRoster> command_rosters;
    // Holds the published (truth) snapshot while it differs from the displayed one, so its rosters can be built on first
    // use. One snapshot at most; replaced or dropped at every displayed publication change.
    std::shared_ptr<const sim::galactic::GalacticSnapshot> command_publication;
    std::shared_ptr<const sim::galactic::GalacticSnapshot> publication;
    EawrGroundInput* input{};
    // Text_Land_Fleet: the first text (TEXT_BASE_LAYOUT) and the second (TEXT_UNKNOWN), each at its own offset.
    EawrHudText* caption{};
    EawrHudText* unknown{};
    std::string caption_text, unknown_text;
    godot::TextureButton* sale{};
    godot::Label* sale_label{};
    viewer::galactic::ObjectId sale_object{}, sale_planet{};
    godot::Vector2 sale_centre;
    std::string sale_text, busy_text;
    std::uint64_t sale_opened{}, sales_submitted{};
    viewer::galactic::ObjectId planet{}, pressed{}, pressed_object{};
    bool control{}, double_release{};
    std::uint64_t rebuilds{}, clicks{}, boxes{}, land_orders{}, rejected{};
    // Which landing command the last land order sent: the whole fleet (LandFleet) or the dragged units (LandUnits).
    bool last_land_units{};
    // #2880: the last accepted WGM-13 launch drop (seat command 18), for reports and receipts.
    std::uint64_t launch_orders{};
    // GHUD-S69: the pad a company was last dropped on, per planet. Presentation only: retail writes a
    // per-object GUI index through its event queue; here it is viewer state, never replayed or saved.
    std::map<viewer::galactic::ObjectId, std::map<viewer::galactic::ObjectId, std::size_t>> pad_slots;
    std::uint64_t reorders{};
    bool drag_sound{}, layout_dirty{};
    std::vector<viewer::galactic::ObjectId> last_launch_units;
    std::vector<viewer::galactic::ObjectId> last_launch_path;
    bool last_launch_land{};
    viewer::galactic::ObjectId last_launch_target{};
    std::uint8_t last_launch_slot{};
    std::optional<std::uint8_t> last_launch_arrival{};
};
} // namespace eawr::presentation::godot_backend
