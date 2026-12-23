#include "eawr/assets/asset_name_resolver.hpp"
#include "eawr/data/ui/cursors.hpp"
#include "eawr/presentation/ui/cursors.hpp"
#include "ui_test_support.hpp"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <new>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {
std::atomic<std::size_t> allocations{};
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void* operator new(const std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* const memory = std::malloc(size == 0 ? 1 : size)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* const memory) noexcept { std::free(memory); }
void operator delete(void* const memory, std::size_t) noexcept { std::free(memory); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace {
using namespace eawr;
namespace ui = presentation::ui;
using test::ui::expect;
void states() {
    expect(ui::hide_battlecam_cursor(true, true, false), "battlecam hides cursor in an active tactical handoff");
    expect(!ui::hide_battlecam_cursor(false, true, false), "ending battlecam restores cursor ownership");
    expect(!ui::hide_battlecam_cursor(true, false, false), "blocked tactical world retains cursor ownership");
    expect(!ui::hide_battlecam_cursor(true, true, true), "modal retains cursor ownership during battlecam");
    {
        ui::CursorInput special;
        special.special_weapon = 0;
        expect(ui::battle_cursor(special) == "POINTER_ATTACK_WITH_SPECIAL_WEAPON_INVALID", "WSW-31: invalid special pick");
        special.special_weapon_valid = true;
        special.passable = false;
        expect(ui::battle_cursor(special) == "POINTER_ATTACK_WITH_SPECIAL_WEAPON_0", "WSW-14: range/terrain does not gate planetary cursor");
        special.special_weapon = 1;
        expect(ui::battle_cursor(special) == "POINTER_ATTACK_WITH_SPECIAL_WEAPON_1", "WSW-15: ion target action");
        special.special_weapon = 2;
        expect(ui::battle_cursor(special) == "POINTER_ATTACK_WITH_SPECIAL_WEAPON_2", "WSW-15: authored action index");
        special.special_weapon = 9;
        expect(ui::battle_cursor(special) == "POINTER_ATTACK_WITH_SPECIAL_WEAPON_INVALID", "WSW-15: unknown action is invalid");
        special.hud = true;
        expect(ui::battle_cursor(special) == "POINTER_NORMAL", "WSW-31: GUI retains pointer ownership");
    }
    ui::CursorInput state;
    const auto check = [&](const std::string_view id) { expect(ui::battle_cursor(state) == id, id.data()); };
    check("POINTER_NORMAL");
    state.hostile = true;
    check("POINTER_NORMAL"); // a hostile contact does not give a select action
    state.hostile = false;
    state.selectable = true;
    check("POINTER_SELECT");
    state.hostile = true;
    state.own_selection = true;
    check("POINTER_ATTACK"); // ship, hardpoint and squadron icon share the hover facts
    state.hostile = state.selectable = false;
    state.movable_selection = true;
    check("POINTER_MOVE");
    state.ctrl = true;
    check("POINTER_ATTACK_MOVE");
    state.alt = true;
    check("POINTER_GUARD");
    state.hostile = true;
    check("POINTER_ATTACK"); // guard modifiers do not turn enemies into escort targets
    state.ctrl = state.alt = state.hostile = false;
    state.mode = ui::OrderMode::attack;
    check("POINTER_ATTACK_ONLY_MODE_NO_UNIT_TARGETED");
    state.hostile = true;
    check("POINTER_ATTACK_ONLY_MODE_UNIT_TARGETED");
    state.passable = false;
    check("POINTER_ATTACK_ONLY_MODE_NO_UNIT_TARGETED");
    state.passable = true;
    state.mode = ui::OrderMode::move;
    check("POINTER_MOVE_ONLY_MODE_PASSABLE_TARGETED");
    state.passable = false;
    check("POINTER_MOVE_ONLY_MODE_NO_PASSABLE_TARGETED");
    state.mode = ui::OrderMode::none;
    state.hostile = false;
    check("POINTER_CANT_MOVE");
    state.own_selection = state.movable_selection = false;
    check("POINTER_CANT_MOVE"); // outside the map is invalid even with nothing selected
    state.own_selection = state.movable_selection = true;
    state.passable = true;
    state.mode = ui::OrderMode::attack_move;
    check("POINTER_ATTACK_MOVE");
    state.mode = ui::OrderMode::guard;
    check("POINTER_GUARD");
    state.mode = ui::OrderMode::none;
    state.alt = true;
    check("POINTER_WAYPOINT_PLACEMENT");
    state = {};
    state.own_selection = true; // a station cannot imply movement
    check("POINTER_NORMAL");
    state = {}; // enemy-only selection has no controllable units
    state.selectable = true;
    check("POINTER_SELECT");
    state.selectable = false;
    check("POINTER_NORMAL");
    state.placing = true;
    check("POINTER_CANT_MOVE");
    state.placement_valid = true;
    check("POINTER_REINFORCEMENTS_LANDING_POINT");
    state.ability = ui::CursorTarget::enemy;
    check("POINTER_TARGET_SPECIAL_ABILITY_TO_ENEMY_OBJECT_INVALID");
    state.ability_valid = true;
    check("POINTER_TARGET_SPECIAL_ABILITY_TO_ENEMY_OBJECT");
    for (const auto& [target, valid, invalid] : std::array{
        std::tuple{ui::CursorTarget::friendly, "POINTER_TARGET_SPECIAL_ABILITY_TO_FRIENDLY_OBJECT", "POINTER_TARGET_SPECIAL_ABILITY_TO_FRIENDLY_OBJECT_INVALID"},
        std::tuple{ui::CursorTarget::terrain, "POINTER_TARGET_SPECIAL_ABILITY_TO_PASSABLE_TERRAIN", "POINTER_TARGET_SPECIAL_ABILITY_TO_PASSABLE_TERRAIN_INVALID"},
        std::tuple{ui::CursorTarget::space_position, "POINTER_TARGET_SPECIAL_ABILITY_TO_SPACE_POSITION", "POINTER_TARGET_SPECIAL_ABILITY_TO_SPACE_POSITION_INVALID"}}) {
        state.ability = target;
        state.ability_valid = true;
        check(valid);
        state.ability_valid = false;
        check(invalid);
    }
    state.hud = true;
    check("POINTER_NORMAL");
    state.camera_rotate = true;
    check("POINTER_MAP_ROTATING_MODE");
    state.camera_pan = true;
    check("POINTER_MAP_SCROLLING_MODE");
    state.dragging = true;
    check("POINTER_DRAG_SELECT_MODE");
    state = {};
    {
        auto garrison = state;
        garrison.garrison_in = true;
        expect(ui::battle_cursor(garrison) == "POINTER_GARRISON_IN", "CU-16: entry pointer");
        garrison.ctrl = true;
        expect(ui::battle_cursor(garrison) != "POINTER_GARRISON_IN", "CU-16: a modifier keeps its own pointer");
        garrison.ctrl = false;
        garrison.garrison_out = true;
        expect(ui::battle_cursor(garrison) == "POINTER_GARRISON_OUT", "CU-16: release pointer");
    }
    state.repair = true;
    check("POINTER_REPAIR_HARDPOINT");
}
void tactical_cursor_selection_unchanged() {
    // CU-04..06: tactical camera grabs and ordinary actions retain their established IDs.
    ui::CursorInput tactical;
    expect(ui::battle_cursor(tactical) == "POINTER_NORMAL", "tactical idle pointer");
    tactical.camera_pan = true;
    expect(ui::battle_cursor(tactical) == "POINTER_MAP_SCROLLING_MODE", "tactical middle pan pointer");
    tactical.camera_pan = false;
    tactical.camera_rotate = true;
    expect(ui::battle_cursor(tactical) == "POINTER_MAP_ROTATING_MODE", "tactical ctrl-middle rotate pointer");
    tactical.camera_rotate = false;
    tactical.movable_selection = true;
    expect(ui::battle_cursor(tactical) == "POINTER_MOVE", "tactical move pointer after grab");
    tactical.own_selection = true;
    tactical.hostile = true;
    expect(ui::battle_cursor(tactical) == "POINTER_ATTACK", "tactical attack pointer after grab");
    tactical.hud = true;
    expect(ui::battle_cursor(tactical) == "POINTER_NORMAL", "tactical HUD pointer");
}
void animation() {
    expect(ui::cursor_frame(0.175, 10, 4) == 0, "delay includes the zero countdown service");
    expect(ui::cursor_frame(0.177, 10, 4) == 1, "animation advances after eleven services");
    expect(ui::cursor_frame(0.705, 10, 4) == 0, "animation wraps");
    expect(ui::cursor_frame(1000.0, 0, 1) == 0, "single frame remains static");
    expect(ui::cursor_frame(std::numeric_limits<double>::infinity(), 5, 4) == 0, "nonfinite clock is safe");
    expect(ui::cursor_frame(-1.0, 5, 4) == 0, "negative clock is safe");
}
void steady_history() {
    ui::CursorInput state;
    state.ability = ui::CursorTarget::enemy;
    const std::string_view long_id = ui::battle_cursor(state);
    ui::CursorHistory history;
    const auto initial = allocations.load(std::memory_order_relaxed);
    history.record(0, long_id, "unit"); // Warm-up retains the long ID and the first sample.
    expect(allocations.load(std::memory_order_relaxed) > initial, "allocation counter sees warm-up allocations");
    const auto steady = [&] {
        const auto before = allocations.load(std::memory_order_relaxed);
        for (std::uint64_t frame = 1; frame <= 10000; ++frame) {
            const std::string_view id = ui::battle_cursor(state);
            history.record(frame, id, "unit");
        }
        expect(allocations.load(std::memory_order_relaxed) == before,
            "unchanged long cursor resolution and history allocate nothing after warm-up");
    };
    steady();
    expect(history.samples().size() == 1, "steady frames record no additional samples");
    for (std::uint64_t frame = 1; frame <= 300; ++frame) {
        state.ability_valid = !state.ability_valid;
        history.record(frame, ui::battle_cursor(state), "unit");
    }
    expect(history.samples().size() == 256, "history remains bounded");
    steady(); // The full diagnostic history must not bring the frame allocation back.
    expect(history.samples().front().id == long_id, "samples own their retained IDs");
}
// Wrong-extension fixture (#6771): a pointer authored as .jpg finds the shipped .dds frames; a pointer whose first
// frame is absent is one EAWR-ASSET-NAME-0001 line.
void wrong_extension() {
    assets::reset_name_misses();
    // The mounted tree is fixed at mount time, so the wrong-extension fixture has its own.
    test::ui::TempTree wrong_tree("cursors-wrong-extension");
    test::ui::write_text(wrong_tree.root / "xml/mousepointerfiles.xml", "<MousePointerFiles><File>MousePointers.xml</File></MousePointerFiles>");
    test::ui::write_text(wrong_tree.root / "xml/mousepointers.xml",
        "<MousePointers><MousePointer Name='POINTER_WRONG'><Base_Texture>wrong_00.jpg</Base_Texture></MousePointer>"
        "<MousePointer Name='POINTER_GONE'><Base_Texture>gone.jpg</Base_Texture></MousePointer></MousePointers>");
    for (const auto name : {"wrong_00.dds", "wrong_01.dds", "wrong_02.dds"})
        test::ui::write_text(wrong_tree.root / "art/textures" / name, "synthetic frame; metadata lookup only");
    const std::array wrong_mounts{vfs::MountSpec{"synthetic", wrong_tree.root, "data", {}}};
    auto wrong_filesystem = vfs::Vfs::mount(wrong_mounts);
    expect(static_cast<bool>(wrong_filesystem), "wrong-extension cursor VFS");
    if (!wrong_filesystem) return;
    const auto wrong = data::ui::load_cursors(wrong_filesystem.value());
    if (!wrong) std::cerr << core::format_diagnostic(wrong.error()) << '\n';
    expect(static_cast<bool>(wrong), "wrong-extension cursor catalog parses");
    if (wrong) {
        expect(wrong.value().at("POINTER_WRONG").frames
                   == std::vector<std::string>{"data/art/textures/wrong_00.dds", "data/art/textures/wrong_01.dds",
                                               "data/art/textures/wrong_02.dds"},
               "a .jpg-named numbered pointer finds its .dds frames and stops at the first gap");
        expect(wrong.value().at("POINTER_GONE").frames.empty(), "a pointer with no art has no frames");
    }
    const auto lines = assets::name_miss_lines();
    expect(lines.size() == 1U && lines.front().starts_with("EAWR-ASSET-NAME-0001 texture 'gone.jpg' not found")
               && lines.front().find("cursor texture") != std::string::npos,
           "one missed pointer is one EAWR-ASSET-NAME-0001 line and the sequence end adds none");
    assets::reset_name_misses();
}
void loader() {
    test::ui::TempTree tree("cursors");
    test::ui::write_text(tree.root / "xml/mousepointerfiles.xml", "<MousePointerFiles><File>MousePointers.xml</File></MousePointerFiles>");
    test::ui::write_text(tree.root / "xml/mousepointers.xml",
        "<MousePointers><MousePointer Name='POINTER_ATTACK'><Base_Texture>attack_00.tga</Base_Texture>"
        "<Hot_X>16</Hot_X><Hot_Y>15</Hot_Y><Anim_Frame_Delay>10</Anim_Frame_Delay></MousePointer>"
        "<MousePointer Name='POINTER_NORMAL'><Base_Texture>static.tga</Base_Texture></MousePointer></MousePointers>");
    for (const auto name : {"attack_00.dds", "attack_01.dds", "attack_03.dds", "static.dds"})
        test::ui::write_text(tree.root / "art/textures" / name, "synthetic frame; metadata lookup only");
    const std::array mounts{vfs::MountSpec{"synthetic", tree.root, "data", {}}};
    auto filesystem = vfs::Vfs::mount(mounts);
    expect(static_cast<bool>(filesystem), "synthetic cursor VFS");
    if (!filesystem) return;
    const auto loaded = data::ui::load_cursors(filesystem.value());
    expect(static_cast<bool>(loaded), "cursor catalog parses");
    if (!loaded) return;
    const auto& attack = loaded.value().at("POINTER_ATTACK");
    expect(attack.hot_x == 16 && attack.hot_y == 15 && attack.frame_delay == 10, "authored hotspot and timing");
    expect(attack.frames.size() == 2, "numbered sequence stops at first gap, TGA resolves DDS");
    expect(loaded.value().at("POINTER_NORMAL").frames.size() == 1, "unnumbered art loads once");
    expect(assets::name_miss_lines().empty(), "the gap that ends a numbered sequence is not a missing name");
    test::ui::write_text(tree.root / "xml/mousepointers.xml",
        "<MousePointers><MousePointer Name='broken'><Base_Texture>static.tga</Base_Texture><Hot_X>-1</Hot_X></MousePointer></MousePointers>");
    expect(!data::ui::load_cursors(filesystem.value()), "negative hotspot is rejected");
    test::ui::write_text(tree.root / "xml/mousepointers.xml", "<!DOCTYPE x><MousePointers/>");
    expect(!data::ui::load_cursors(filesystem.value()), "hardened XML rejects doctype");
    if (auto corpus = test::ui::foc_corpus("cursors")) {
        const auto actual = data::ui::load_cursors(*corpus);
        expect(static_cast<bool>(actual), "installed FoC pointers load");
        if (actual) {
            expect(actual.value().size() == 53, "complete FoC pointer catalog");
            expect(actual.value().at("POINTER_ATTACK").frames.size() == 4, "attack animation has four consecutive frames");
            expect(actual.value().at("POINTER_ATTACK").hot_x == 16, "attack click offset is authored");
        }
    }
}
}
// CU-13/CU-14: the command bar's own pointer after the drag box and camera grab, before any world action.
void command_bar_pointer() {
    ui::CursorInput input;
    input.can_grab = true;
    expect(ui::battle_cursor(input) == "POINTER_CAN_GRAB", "CU-13: a grabbable control shows the open hand");
    input.own_selection = input.movable_selection = true;
    expect(ui::battle_cursor(input) == "POINTER_CAN_GRAB", "CU-13: the hand comes before the move pointer");
    input.grabbing = true;
    expect(ui::battle_cursor(input) == "POINTER_GRABBING", "CU-13: a dragged control shows the closed hand");
    input.locked = true;
    expect(ui::battle_cursor(input) == "POINTER_WAIT", "CU-14: the control lock comes before the hands");
    input.camera_pan = true;
    expect(ui::battle_cursor(input) == "POINTER_MAP_SCROLLING_MODE", "CU-04: the camera grab keeps its pointer");
    input = {};
    input.hud = true; input.can_grab = true; input.special_weapon = 0; input.special_weapon_valid = true;
    expect(ui::battle_cursor(input) == "POINTER_NORMAL", "CU-13: over the HUD, targeting keeps the HUD pointer");
    input.hud = false;
    expect(ui::battle_cursor(input) == "POINTER_CAN_GRAB", "CU-13: off the HUD the command bar's pointer still comes first");
}
// CU-13 (#9987): retail's hand follows the hovered control's state only (shown, enabled, authored Drag_And_Drop), never its
// owner: a hostile fleet icon on the galactic map shows the open hand like an own one (debug build read + live retail
// hover, Origin of Corruption at Hypori: hostile icon, own icons and empty space). Ownership refuses the drag at press.
void grab_hover_ignores_owner() {
    ui::CursorInput input;
    input.hud = true; input.hostile = true; input.can_grab = true;
    expect(ui::battle_cursor(input) == "POINTER_CAN_GRAB", "CU-13: a hostile control that is grabbable shows the hand");
    input.hostile = false;
    expect(ui::battle_cursor(input) == "POINTER_CAN_GRAB", "CU-13: an own grabbable control shows the same hand");
    input.can_grab = false;
    expect(ui::battle_cursor(input) == "POINTER_NORMAL", "CU-13: a control that is not grabbable shows the normal pointer");
    input = {};
    input.hostile = true;
    expect(ui::battle_cursor(input) == "POINTER_NORMAL", "CU-13: empty space keeps the normal pointer, with or without a hostile hover");
}
// CU-03 (owner 2026-12-08): level 1 is the art's own pixels, a higher resolution never enlarges it.
void pointer_scale() {
    expect(ui::cursor_scale(1, 1024, 768) == 1.0, "CU-03: the reference size draws the art's pixels");
    expect(ui::cursor_scale(1, 1280, 720) == 1.0, "CU-03: a smaller window keeps the art's size");
    expect(ui::cursor_scale(1, 1920, 1080) == 1.0, "CU-03: 1080p draws the art's pixels");
    expect(ui::cursor_scale(1, 2560, 1440) == 1.0, "CU-03: 1440p draws the art's pixels");
    expect(ui::cursor_scale(1, 2560, 1080) == 1.0, "CU-03: ultrawide draws the art's pixels");
    expect(ui::cursor_scale(1, 0, 0) == 1.0, "CU-03: an empty viewport keeps the art's size");
}
// CU-15 (owner 2026-12-09): three levels; 3 is the size before 2026-12-08 (the HUD reference scale, never below 1), 2 the linear middle.
void pointer_size_levels() {
    const auto close_to = [](const double a, const double b) { return std::abs(a - b) < 1e-9; };
    expect(ui::cursor_size_default == 1, "CU-15: the default level is 1");
    expect(ui::cursor_scale(ui::cursor_size_default, 1920, 1080) == 1.0, "CU-15: the default level is today's size");
    expect(close_to(ui::cursor_scale(3, 1920, 1080), 1080.0 / 768.0), "CU-15: level 3 at 1080p is the old HUD-scale pointer");
    expect(close_to(ui::cursor_scale(2, 1920, 1080), 1.0 + (1080.0 / 768.0 - 1.0) / 2.0), "CU-15: level 2 at 1080p is halfway");
    expect(close_to(ui::cursor_scale(3, 2560, 1440), 1440.0 / 768.0), "CU-15: level 3 at 1440p");
    expect(close_to(ui::cursor_scale(2, 2560, 1440), 1.0 + (1440.0 / 768.0 - 1.0) / 2.0), "CU-15: level 2 at 1440p");
    expect(close_to(ui::cursor_scale(3, 3840, 2160), 2160.0 / 768.0), "CU-15: level 3 at 4K");
    expect(close_to(ui::cursor_scale(3, 2560, 1080), 1080.0 / 768.0), "CU-15: level 3 on an ultrawide follows the height");
    expect(close_to(ui::cursor_scale(3, 2048, 2048), 2.0), "CU-15: level 3 on a narrow window follows the width (old rule)");
    for (const int level : {1, 2, 3}) {
        expect(ui::cursor_scale(level, 1280, 720) == 1.0, "CU-15: at or below the reference size every level is the art's size");
        expect(ui::cursor_scale(level, 0, 0) == 1.0, "CU-15: an empty viewport keeps the art's size at every level");
    }
    const double one = ui::cursor_scale(1, 3840, 2160), two = ui::cursor_scale(2, 3840, 2160), three = ui::cursor_scale(3, 3840, 2160);
    expect(one < two && two < three && close_to(two - one, three - two), "CU-15: the three levels are evenly spaced");
    expect(ui::cursor_scale(0, 1920, 1080) == ui::cursor_scale(1, 1920, 1080), "CU-15: a level below 1 reads as 1");
    expect(ui::cursor_scale(7, 1920, 1080) == ui::cursor_scale(3, 1920, 1080), "CU-15: a level above 3 reads as 3");
}
// CU-15: the size and hot spot of one 32x32 pointer (hot spot 3,5) and of a 128x128 one at each level at 1080p.
void pointer_size_pixels() {
    const auto pixels = [](const int level, const int side, const int hx, const int hy, const int largest) {
        const double scale = ui::cursor_fit_scale(ui::cursor_scale(level, 1920, 1080), largest);
        return ui::cursor_pixels(side, side, hx, hy, scale);
    };
    expect(pixels(1, 32, 3, 5, 32) == ui::CursorPixels{32, 32, 3, 5}, "CU-15: level 1 keeps the art's size and hot spot");
    expect(pixels(2, 32, 3, 5, 32) == ui::CursorPixels{39, 39, 3, 6}, "CU-15: level 2 is 39 pixels with the hot spot at 3,6");
    expect(pixels(3, 32, 3, 5, 32) == ui::CursorPixels{45, 45, 4, 7}, "CU-15: level 3 is 45 pixels with the hot spot at 4,7");
    expect(pixels(3, 32, 0, 0, 32) == ui::CursorPixels{45, 45, 0, 0}, "CU-15: a hot spot at the corner stays at the corner");
    expect(pixels(3, 32, 31, 31, 32) == ui::CursorPixels{45, 45, 43, 43}, "CU-15: the far corner's hot spot scales with the art");
    expect(ui::cursor_pixels(1, 1, 0, 0, 0.2) == ui::CursorPixels{1, 1, 0, 0}, "CU-15: a frame is never smaller than one pixel");
    expect(ui::cursor_pixels(8, 8, 7, 7, 1.04) == ui::CursorPixels{8, 8, 7, 7}, "CU-15: the hot spot stays inside the frame");
    // A hardware pointer stops at 256 pixels on a side.
    expect(ui::cursor_fit_scale(10.0, 128) == 2.0, "CU-15: the scale stops where the largest frame reaches 256 pixels");
    expect(ui::cursor_fit_scale(1.4, 128) == 1.4, "CU-15: a scale under the limit is kept");
    expect(ui::cursor_fit_scale(0.0, 32) == 1.0 && ui::cursor_fit_scale(-1.0, 32) == 1.0, "CU-15: a bad scale is the art's size");
    expect(pixels(3, 128, 64, 64, 128) == ui::CursorPixels{180, 180, 90, 90}, "CU-15: a 128 pixel pointer at level 3 is 180 pixels");
}
int main() {
    command_bar_pointer(); grab_hover_ignores_owner(); pointer_scale(); pointer_size_levels(); pointer_size_pixels();
    states(); tactical_cursor_selection_unchanged(); animation(); steady_history(); loader(); wrong_extension();
    return eawr::test::ui::failures() ? 1 : 0;
}
