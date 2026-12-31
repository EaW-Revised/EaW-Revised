"""The tactical space HUD shell (P2-20a, #83; docs/ui/ui-layer.md 1.3).

`--eawr-hud tactical` draws the faction's shell over a map: the faceplate and
help droid, the radar's scan lines as the empty minimap frame, the options
button and the planet name. `--eawr-hud-probe` pushes left clicks through
Godot's real GUI dispatch and reports which reached the world (UI-I1/UI-I2).
`--eawr-ui-gallery --eawr-ui-hud <faction>` draws the same HUD at the window's
size, for 1080-line and ultrawide checks.

The structural half runs everywhere. The graphical half is opt-in: set
EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT.
It extracts the four faces from that install into a temporary cache, which is
deleted after the run; only the reports and captures are kept.
"""

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/presentation/renderer"))
from viewer_mode_sources import source_text  # noqa: E402

SRC = ROOT / "apps/viewer/src"
UI = ROOT / "src/presentation/godot/ui"
TOOL = ROOT / "tools/fonts/extract_eaw_fonts.py"
CAMERA = ROOT / "apps/viewer/project/config/coruscant-space-map-camera.xml"
CORUSCANT = "data/art/maps/_mp_space_coruscant.ted"

RUNTIME = bool(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST"))
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")
FACEPLATES = {
    "empire": "i_galactic_dashboard_skirmish.tga",
    "rebel": "i_galactic_dashboard_skirmish_rebel.tga",
    "underworld": "i_galactic_dashboard_skirmish_under.tga",
}


class TacticalHudStructure(unittest.TestCase):
    def test_campaign_colour_rows_reach_the_viewer_surfaces(self):
        # The C++ minimap contracts exercise the builders' output; these checks keep
        # each production hand-off connected to the row that the viewer consumes.
        hud = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        self.assertIn("blip = presentation::ui::tactical_radar_unit(std::move(blip), live.tactical_colour_input(instance.owner));", hud)
        self.assertIn("participant_blip_colour(instance, blip.type, blip);", hud)
        self.assertIn("participant_blip_colour(*container, blip.type, blip);", hud)
        self.assertIn("view.units.push_back(std::move(blip));", hud)
        self.assertIn("view.memories.push_back(presentation::ui::tactical_radar_memory(std::move(memory), live.tactical_colour_input(stored.owner)));", hud)
        self.assertIn("return presentation::ui::tactical_capture_endpoint(fallback, live.tactical_colour_input(owner));", hud)
        self.assertIn("capture_colour(instance.owner)", hud)
        self.assertIn("capture_colour(target)", hud)
        world = (SRC / "world_ui_groups.cpp").read_text(encoding="utf-8")
        self.assertIn("const ui::Rgb tint = ui::tactical_world_icon(original_tint, frame.live->tactical_colour_input(owner));", world)
        self.assertIn("identity_geometry_.push_back({entity, screen, aligned_frame, aligned_inner, tint, owner, icon_tint});", world)
        inputs = (SRC / "live_session_economy.cpp").read_text(encoding="utf-8")
        self.assertIn("static_cast<bool>(options_.borrowed_battle)", inputs)
        self.assertIn("observer_multiplayer(), saved && saved->gameplay.simplified_faction_colours", inputs)

    def test_tooltip_draws_above_every_tactical_panel_within_the_host_hud(self):
        view = (UI / "unit_cards_view.cpp").read_text(encoding="utf-8")
        setup = view[view.index("void EawrUnitCards::setup("):view.index("void EawrUnitCards::show(")]
        self.assertIn('tooltip_layer_->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);', setup)
        self.assertIn('tooltip_layer_->set_z_as_relative(true);', setup)
        self.assertIn('tooltip_layer_->set_z_index(setup_.tooltip_z_index);', setup)
        build = (UI / "tactical_hud_build.cpp").read_text(encoding="utf-8")
        tooltip_z = int(re.search(r'cards.tooltip_z_index = (\d+);', build)[1])
        # The reinforcement pane is part of production; all panels share the
        # tactical canvas and currently have the default relative depth zero.
        self.assertIn('production.reinforce = state.shell.reinforcement;', build)
        for panel in ('cards', 'production', 'abilities', 'heroes', 'minimap'):
            self.assertIn(f'state.hud->add_child(state.{panel});', build)
        # Explicit depths in the build file (e.g. the super-laser switch's alternate
        # texture) are fine while they stay below the tooltip layer (checked below).
        self.assertGreater(tooltip_z, 0)
        for path in UI.glob("*.cpp"):
            for value in re.findall(r'set_z_index\((\d+)\)', path.read_text(encoding="utf-8")):
                self.assertGreater(tooltip_z, int(value), path.name)
        self.assertIn('popup_.initialize(*tooltip_layer_);', setup)
        self.assertIn('tooltip_.draw(*tooltip_layer_,', view)
        draw = view[view.index('void EawrUnitCards::_draw()'):view.index('void EncyclopediaPopupRenderer::draw(')]
        cards, tooltip = draw.split('void EawrUnitCards::draw_tooltip()')
        self.assertNotIn('popup_.draw(', cards)
        self.assertIn('popup_.draw(*tooltip_layer_,', tooltip)
        self.assertIn('tooltip_layer_->draw_rect(tooltip_rect_', tooltip)
        redraw = view[view.index('void EawrUnitCards::redraw()'):view.index('void EawrUnitCards::draw_tooltip()')]
        self.assertIn('queue_redraw();', redraw)
        self.assertIn('tooltip_layer_->queue_redraw();', redraw)

    def test_shared_galactic_fleet_tooltip_stays_below_modal_dialogs(self):
        header = (UI / "unit_cards_view.hpp").read_text(encoding="utf-8")
        self.assertIn('std::int32_t tooltip_z_index{};', header)
        fleet = (SRC / "galactic/galactic_fleet_hud.cpp").read_text(encoding="utf-8")
        self.assertNotIn('tooltip_z_index', fleet)  # Keep the default relative zero.
        fleet_arg = re.search(r'fleet_popup->set_z_index\(([^)]+)\)', fleet)
        self.assertIsNotNone(fleet_arg, "the fleet popup sets its z index")
        fleet_arg = fleet_arg[1].strip()
        if fleet_arg.isdigit():
            fleet_z = int(fleet_arg)
        else:
            # #9387: galactic hover cards take a named depth from the shared layer table.
            layer = re.fullmatch(r'(?:galactic_view::)?hud_layer::(\w+)', fleet_arg)
            self.assertIsNotNone(layer, fleet_arg)
            layers = (SRC / "galactic" / "hud_layers.hpp").read_text(encoding="utf-8")
            value = re.search(r'inline constexpr int ' + layer[1] + r' = (\d+);', layers)
            self.assertIsNotNone(value, layer[1])
            fleet_z = int(value[1])
        # The tooltip is a child drawn after the fleet popup at its depth.
        # The campaign score dialog owns a CanvasLayer above the credits roll, so it is
        # above every in-host z by construction and carries no explicit z.
        score = (SRC / "galactic" / "campaign_score_dialog.cpp").read_text(encoding="utf-8")
        self.assertIn('layer_->set_layer(EawrCreditsScreen::layer_index + 1);', score)
        for name in ('battle_dialog.cpp', 'black_market_hud.cpp',
                     'corruption_hud.cpp', 'hero_action_hud.cpp', 'weapon_action_hud.cpp'):
            modal = (SRC / "galactic" / name).read_text(encoding="utf-8")
            modal_z = [int(z) for z in re.findall(r'(?:root_|[\w.]+blocker)->set_z_index\((\d+)\)', modal)]
            self.assertTrue(modal_z, name)
            self.assertLess(fleet_z, min(modal_z), name)

    def test_galactic_battle_zoom_fade_covers_the_hud_below_the_battle_dialog(self):
        layers = (SRC / "galactic" / "hud_layers.hpp").read_text(encoding="utf-8")
        fade_z = int(re.search(r'inline constexpr int screen_fade = (\d+);', layers)[1])
        mode = (SRC / "galactic" / "galactic_mode.cpp").read_text(encoding="utf-8")
        self.assertIn('rect->set_z_as_relative(false);\n        rect->set_z_index(galactic_view::hud_layer::screen_fade);', mode)
        drag = (SRC / "galactic" / "fleet_drag.cpp").read_text(encoding="utf-8")
        dialog = (SRC / "galactic" / "battle_dialog.cpp").read_text(encoding="utf-8")
        self.assertLess(int(re.search(r'set_z_index\((\d+)\)', drag)[1]), fade_z)
        self.assertLess(fade_z, int(re.search(r'root_->set_z_index\((\d+)\)', dialog)[1]))

    def test_resume_rollover_uses_token_art_and_leaves_absent_art_silent(self):
        # TM-14: present art resolves normally (including missing-file diagnostics);
        # no authored hover art leaves the base and caption without an extra quad.
        hud = (UI / "tactical_hud_build.cpp").read_text(encoding="utf-8")
        rollover = hud[hud.index("// TM-14:"):hud.index("if (!overlay.pause_text")]
        self.assertIn("resume_component->list(data::ui::Field::mouse_over_texture_name)", rollover)
        self.assertNotIn("->text(", rollover)
        self.assertIn("if (!rollover.empty() && !rollover.front().empty()) {", rollover)
        self.assertIn('state.command_texture(rollover.front(), "Resume rollover")', rollover)
        self.assertNotIn("true", rollover)  # Do not silence a named missing asset.
        overlay = (UI / "battle_overlay.cpp").read_text(encoding="utf-8")
        self.assertIn("if (style_.pause_rollover.is_valid()) resume_->set_rollover(style_.pause_rollover, style_.pause_rollover_swap);", overlay)

    def test_the_hud_is_wired_into_the_map_mode_the_gallery_and_the_build(self):
        build = source_text("apps/viewer/CMakeLists.txt")
        for source in ("src/map_mode_hud.cpp", "src/presentation/godot/ui/tactical_hud.cpp",
                       "src/presentation/ui/hud_shell.cpp"):
            self.assertIn(source, build)
        self.assertIn("register_tactical_hud_classes()", (SRC / "register_types.cpp").read_text(encoding="utf-8"))
        map_mode = source_text("apps/viewer/src/map_mode.cpp")
        # Both the land path and the space hand-off build the HUD.
        self.assertEqual(map_mode.count("state.build_hud(host, map.context_name)"), 2)
        self.assertIn("state.hud->world_input(event)", map_mode)
        # On by default in a live session (#316), for its local player's faction.
        hud_arguments = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        self.assertIn('if (mode.empty() && live_session) mode = "tactical";', hud_arguments)
        self.assertIn("live_session->local_faction()", hud_arguments)
        self.assertIn("build_hud_page(", source_text("apps/viewer/src/ui_gallery_mode.cpp"))

    def test_the_shell_comes_from_game_data(self):
        hud = source_text("src/presentation/godot/ui/tactical_hud.cpp")
        for call in ("load_command_bar(", "load_shell_anchors(", "load_atlas(",
                     "hud_view_model(", "load_language_text_database("):
            self.assertIn(call, hud)
        # src/presentation/godot never touches std::filesystem (asset_io_boundary): the
        # viewer mounts the UI-05 font cache and hands the HUD the loaded FontCache.
        self.assertNotIn("load_font_cache(", hud)
        self.assertIn("load_font_cache(", (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8"))
        self.assertIn("EawrUiHitMask", hud)
        for path in (UI / "tactical_hud.cpp", UI / "tactical_hud.hpp", SRC / "map_mode_hud.cpp"):
            text = source_text(path.relative_to(ROOT).as_posix())
            self.assertNotIn(".tga\"", text, path)
            self.assertNotIn(".ttf\"", text, path)

    def test_the_options_button_takes_the_pointer_on_its_mesh_only(self):
        # FoC picks the shell mesh, not the drawn art (docs/ui/ui-layer.md 1.3):
        # the button spans its art quad, but only its component rect (the hit
        # mask's rect) is interactive.
        hud = source_text("src/presentation/godot/ui/tactical_hud.cpp")
        self.assertIn("bool _has_point(const Vector2& point) const override {", hud)
        self.assertIn("return hit_rect_.has_point(point)", hud)
        self.assertIn("setup.options_hit = look.rect;", hud)
        self.assertIn("button->set_hit_rect(", hud)
        for probe in ("options_inside_left", "options_inside_right", "options_overhang_left", "options_overhang_right"):
            self.assertIn(f'"{probe}"', hud)
        # The hit mask's component rects are the same shell anchor rects.
        shell = (ROOT / "src/presentation/ui/hud_shell.cpp").read_text(encoding="utf-8")
        self.assertIn("button.rect = anchor.rect;", shell)

    def test_ability_buttons_follow_the_foc_command_bar(self):
        # #454 (docs/behaviour/foc-ability-buttons.md): the buttons come from the shell's
        # special_button_NN components, draw over the cards and hand their clicks to the battle input.
        build = source_text("apps/viewer/CMakeLists.txt")
        for source in ("src/presentation/ui/ability_buttons.cpp", "src/presentation/godot/ui/ability_buttons_view.cpp"):
            self.assertIn(source, build)
        hud = source_text("src/presentation/godot/ui/tactical_hud.cpp")
        self.assertIn("GDREGISTER_CLASS(EawrAbilityButtons);", hud)
        self.assertIn("abilities.buttons = state.shell.ability_buttons;", hud)
        self.assertIn('constexpr std::string_view ability_stem = "special_button_";',
                      (ROOT / "src/presentation/ui/hud_shell.cpp").read_text(encoding="utf-8"))
        wiring = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        self.assertIn("battle->set_ability_icon(", wiring)
        self.assertIn("ui::ability_bar(card_layout_, card_units_, state, ability_icon_)",
                      source_text("apps/viewer/src/battle_input_cards.cpp"))
        for call in ("abilities->set_click(", "input->ability_click(index, right, *live)", "battle->set_ability_point("):
            self.assertIn(call, wiring)
        # #530: the cards and the ability bar refresh together in State::sync_cards(), which the
        # tick and the input paths both call.
        self.assertIn("hud->set_ability_bar(battle->ability_bar());", wiring)
        self.assertEqual(source_text("apps/viewer/src/map_mode.cpp").count("state.sync_cards();"), 2)
        note = (ROOT / "docs/behaviour/foc-ability-buttons.md").read_text(encoding="utf-8")
        for rule in ("CBA-01", "CBA-05", "CBA-06", "CBA-08", "CBA-09", "CBA-10", "Interface to the simulation"):
            self.assertIn(rule, note)

    def test_unit_cards_follow_the_foc_command_bar(self):
        # #425: the selection's cards are drawn in the shell's own card slots and a card click goes
        # back to the battle's selection (docs/behaviour/foc-unit-cards.md).
        build = source_text("apps/viewer/CMakeLists.txt")
        for source in ("src/presentation/ui/unit_cards.cpp", "src/presentation/godot/ui/unit_cards_view.cpp"):
            self.assertIn(source, build)
        hud = source_text("src/presentation/godot/ui/tactical_hud.cpp")
        self.assertIn("GDREGISTER_CLASS(EawrUnitCards);", hud)
        self.assertIn("cards.slots = state.shell.card_slots;", hud)
        wiring = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        for call in ("battle->set_card_slots(cards->slot_count());", "cards->set_click(", "input->card_click(slot, shift, *live)",
                     "battle->set_card_point(", "cards->set_clock("):
            self.assertIn(call, wiring)
        # #530: outside production mode (PU-60) State::sync_cards() shows the selection's cards.
        self.assertIn("hud->set_unit_cards(battle->card_layout(), battle->card_units());", wiring)
        view = (UI / "unit_cards_view.cpp").read_text(encoding="utf-8")
        # FoC's command bar runs a component's left action on the release over it, and on a double click.
        self.assertIn("button->is_double_click()", view)
        self.assertIn("spend_release_", view)
        # Only the slot meshes take the pointer.
        self.assertIn("bool EawrUnitCards::_has_point(const Vector2& point) const { return slot_at(point).has_value(); }",
                      view)
        note = (ROOT / "docs/behaviour/foc-unit-cards.md").read_text(encoding="utf-8")
        self.assertNotRegex(note, r"0x[0-9a-fA-F]{6,}")
        for heading in ("## Layout", "## Clicks", "## Unverified"):
            self.assertIn(heading, note)

    def test_the_hero_tray_follows_the_hero_frames(self):
        # #944 (WHE-44..46, HCB-44): the tray is drawn in the two hero frame shells, fed from the snapshot's
        # heroes, hides with the command bar and never reaches the simulation.
        build = source_text("apps/viewer/CMakeLists.txt")
        for source in ("src/presentation/ui/hero_tray.cpp", "src/presentation/godot/ui/hero_tray_view.cpp"):
            self.assertIn(source, build)
        hud = source_text("src/presentation/godot/ui/tactical_hud.cpp")
        self.assertIn("GDREGISTER_CLASS(EawrHeroTray);", hud)
        self.assertIn("model::hero_frame_model(catalog, side)", hud)
        self.assertIn("state.hud->add_child(state.heroes);", hud)
        self.assertIn('\\"hero_tray\\"', (UI / "tactical_hud_report.cpp").read_text(encoding="utf-8"))
        wiring = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        for call in ("battle->refresh_heroes(*live_session);", "hero_tray_revision != battle->hero_revision()",
                     "hud->set_hero_tray("):
            self.assertIn(call, wiring)
        view = (UI / "hero_tray_view.cpp").read_text(encoding="utf-8")
        # Only an occupied icon takes the pointer; the frame art does not.
        self.assertIn("bool EawrHeroTray::_has_point(const Vector2& point) const { return slot_at(point).has_value(); }", view)
        # An unchanged roster costs no redraw.
        self.assertIn("if (friendly == icons_[0] && hostile == icons_[1]) return;", view)
        # Presentation only: callbacks leave selection/order effects with the viewer.
        # Check code dependencies, not explanatory comments about the admitted target.
        model = (ROOT / "src/presentation/ui/hero_tray.cpp").read_text(encoding="utf-8")
        code = re.sub(r"//[^\n]*|/\*.*?\*/", "", model, flags=re.DOTALL)
        self.assertNotIn("submit", code)
        self.assertNotIn("command", code.lower().replace("command_bar", ""))

    def test_scrolling_shell_meshes_keep_their_rate_in_every_consumer(self):
        # #9883 (HCB-M1): the pause shell, the reinforcement pane and the hero frame draw a MeshAlphaScroll mesh at the
        # UV its rate gives now, not at the authored UV.
        for source in (UI / "tactical_hud_build.cpp", SRC / "galactic/pause_banner_widget.cpp"):
            text = source.read_text(encoding="utf-8")
            push = text[text.index("pause_meshes.push_back("):]
            self.assertIn("mesh.uv_scroll_rate", push[:push.index(";")], source.name)
        for name, clock in (("battle_overlay.cpp", "pause_effect_time_"), ("production_view.cpp", "effect_time_"),
                            ("hero_tray_view.cpp", "effect_time")):
            text = (UI / name).read_text(encoding="utf-8")
            self.assertIn(f"scrolled_shell_uv(vertex.uv, mesh.uv_scroll_rate, {clock})", text, name)
            self.assertNotIn("uvs.push_back(Vector2(vertex.uv.x, vertex.uv.y));", text, name)
            self.assertIn("advance_shell_effect_time(", text, name)
        # One wrap constant: the environment's effect clock.
        self.assertNotIn("28800.0", (UI / "tactical_hud_shell.cpp").read_text(encoding="utf-8"))

    def test_the_hud_items_have_a_draw_order_of_their_own(self):
        # HCB-09a: the engine sorts sibling canvas items by draw index only, and does not keep the order of equal ones above
        # 16 siblings. Every raw item of the battle HUD that something else lies on sets its index.
        for name, items in (("tactical_hud_shell.cpp", 2), ("production_view.cpp", 2), ("battle_overlay.cpp", 1)):
            text = (UI / name).read_text(encoding="utf-8")
            parented = re.findall(r"canvas_item_set_parent\((\w+), get_canvas_item\(\)\);", text)
            self.assertEqual(len(parented), items, name)
            for item in parented:
                self.assertIn(f"canvas_item_set_draw_index({item},", text, name)
        shell = (UI / "tactical_hud_shell.cpp").read_text(encoding="utf-8")
        self.assertIn("planet_.set_draw_index(planet_draw_index);", shell)

    def test_the_build_tray_items_have_a_draw_order_of_their_own(self):
        # HCB-09a (#12970): the tray's back and frame, its riding art and its queue strip's art are one item for each mesh of a
        # mod's bar. Each list sets its indices once it is complete; ui_build_tray_geometry_contracts holds the numbers.
        for name, items, owner in (("galactic_build_tray.cpp", "backdrop_items_", "panel_"),
                                   ("galactic_build_tray_replace.cpp", "riding_items_", "riding_art_"),
                                   ("galactic_queue_strip.cpp", "items_", "art_")):
            text = (SRC / "galactic" / name).read_text(encoding="utf-8")
            self.assertEqual(text.count(f"canvas_item_set_parent(item, {owner}->get_canvas_item());"), 1, name)
            self.assertEqual(len(re.findall(rf"\b{items}\.push_back\(item\);", text)), 1, name)
            order = f"canvas_item_set_draw_index({items}[index], tray::layer_draw_index(index, {items}.size()));"
            self.assertEqual(text.count(order), 1, name)
        strip = (SRC / "galactic/galactic_queue_strip.cpp").read_text(encoding="utf-8")
        self.assertRegex(strip, r"centre_up_ = draw_art\([^;]*\);\s*order_art\(\);")

    def test_the_hero_highlight_is_the_game_clock_driven_glow_effect(self):
        # #9412 (WHE-46/74): an automatic ability plays the hero-glow particle effect on the slot; the rollover
        # art is for the pointer only. The effect runs on the battle's game clock, so a paused game freezes it.
        view = (UI / "hero_tray_view.cpp").read_text(encoding="utf-8")
        self.assertIn("if (hovered && setup_.texture", view)
        self.assertNotIn("icon.automatic) && setup_.texture", view)
        self.assertIn("active[slot] = icons[slot].automatic;", view)
        self.assertIn("glow->update(std::span<const bool>(active.data(), count), seconds);", view)
        self.assertNotIn("steady_clock", view)
        wiring = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        self.assertIn("hud->hero_tray()->set_game_clock(", wiring)
        build = (UI / "tactical_hud_build.cpp").read_text(encoding="utf-8")
        self.assertIn("hero_glow_model_name", build)
        self.assertIn("particles/hero_glow.cpp", source_text("src/presentation/sources.cmake"))

    def test_the_minimap_is_drawn_in_the_radar_mesh(self):
        # #455 (docs/behaviour/foc-minimap.md): the minimap model, its Godot control and the live
        # battle's per-frame hand-off.
        build = source_text("apps/viewer/CMakeLists.txt")
        for source in ("src/presentation/ui/minimap.cpp", "src/presentation/godot/ui/minimap_view.cpp"):
            self.assertIn(source, build)
        hud = source_text("src/presentation/godot/ui/tactical_hud.cpp")
        self.assertIn("GDREGISTER_CLASS(EawrMinimap);", hud)
        self.assertIn("minimap.rect = *state.shell.minimap;", hud)
        self.assertIn("state.minimap_fog.advance(", hud)
        self.assertIn("state.sync_minimap();", source_text("apps/viewer/src/map_mode.cpp"))
        wiring = (SRC / "map_mode_hud.cpp").read_text(encoding="utf-8")
        for call in ("hud->set_minimap_handlers(", "battle_space->live_camera_focus(", "input->minimap_move(",
                     "battle->ground_corners(minimap_height.value_or(0.0))",
                     "hud->minimap_looks(name->second).visible", "live.visible_units()"):
            self.assertIn(call, wiring)
        note = (ROOT / "docs/behaviour/foc-minimap.md").read_text(encoding="utf-8")
        for rule in ("MM-01", "MM-04", "MM-09", "MM-10", "MM-11", "MM-13"):
            self.assertIn(rule, note)


def extract_fonts(directory):
    extracted = subprocess.run([sys.executable, str(TOOL), "--game-root", GAME_ROOT, "--out", str(directory),
                                "--allow-unknown-build", "--json"],
                               capture_output=True, text=True, timeout=120, check=False)
    if extracted.returncode != 0:
        raise RuntimeError(extracted.stderr)


def run(test, arguments, report, resolution=None):
    executable = os.environ.get("EAWR_GODOT_EXECUTABLE")
    test.assertTrue(executable, "EAWR_GODOT_EXECUTABLE must name the pinned Godot binary")
    engine = ["--resolution", resolution] if resolution else []
    completed = subprocess.run(
        [executable, *engine, "--path", str(ROOT / "apps/viewer/project"), "--",
         "--eawr-game-root", GAME_ROOT, *arguments, "--eawr-report", str(report)],
        cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False, timeout=600)
    test.assertTrue(report.is_file(), completed.stdout)
    result = json.loads(report.read_text(encoding="utf-8"))
    test.assertEqual(completed.returncode, 0, result.get("failure") or completed.stdout)
    return result, completed.stdout


@unittest.skipUnless(RUNTIME and GAME_ROOT,
                     "set EAWR_GODOT_VIEWER_RUNTIME_TEST, EAWR_GODOT_EXECUTABLE and EAWR_EAW_GAME_ROOT")
class TacticalHudGraphical(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.directory = pathlib.Path(tempfile.mkdtemp(prefix="eawr-tactical-hud-"))
        # A temporary cache, removed after the class, so no font leaves the host.
        cls.cache = pathlib.Path(tempfile.mkdtemp(prefix="eawr-font-cache-"))
        extract_fonts(cls.cache)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.cache, ignore_errors=True)

    def test_tactical_beacon_overlay_fills_button_in_each_state(self):
        # The GC natural-size opt-in must leave the shared tactical button's
        # existing full-control overlay geometry intact in every state.
        driver = self.directory / "tactical-beacon-geometry.gd"
        driver.write_text('''extends SceneTree
var frame = 0
var button
var overlay
var states = ["normal", "hover", "pressed", "disabled"]
func _initialize():
    call_deferred("start")
func start():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func motion(point):
    var event = InputEventMouseMotion.new()
    event.position = point
    event.global_position = point
    Input.parse_input_event(event)
func _process(_delta):
    frame += 1
    if frame == 60:
        button = root.find_child("b_special_weapon2", true, false)
        assert(button != null, "tactical beacon button absent")
        var layers = button.get_children().filter(func(child): return child is TextureRect)
        assert(layers.size() >= 2, "tactical beacon overlay absent")
        overlay = layers[1]
        var canvas = CanvasLayer.new()
        canvas.layer = 100
        root.add_child(canvas)
        button.reparent(canvas)
        button.show()
        button.position = Vector2(100, 100)
        button.size = Vector2(80, 40)
        current_scene.process_mode = Node.PROCESS_MODE_DISABLED
    if frame >= 70 and frame < 350:
        var state = "normal" if frame < 90 else "hover" if frame < 310 else "pressed" if frame < 330 else "disabled"
        var phase = frame - (70 if state == "normal" else 90 if state == "hover" else 310 if state == "pressed" else 330)
        if phase == 0:
            button.disabled = false
            button.set_pressed_no_signal(false)
            button.emit_signal("button_up")
            motion(Vector2(1100, 100))
        if phase == 3:
            if state == "pressed":
                button.set_pressed_no_signal(true)
                button.emit_signal("button_down")
            if state == "disabled":
                button.disabled = true
                button.emit_signal("mouse_exited")
        if state == "hover" and phase >= 3 and phase < 203 and not button.is_hovered():
            var cell = phase - 3
            motion(button.global_position + Vector2(2 + 4 * (cell % 20), 2 + 4 * int(cell / 20)))
        if phase == (210 if state == "hover" else 10):
            if state == "hover": assert(button.is_hovered(), "beacon did not receive hover")
            assert(overlay.position.is_equal_approx(Vector2.ZERO), state + " overlay moved")
            assert(overlay.size.is_equal_approx(button.size), state + " overlay no longer fills button")
            print("TACTICAL BEACON ", state, " ", overlay.get_rect())
    if frame == 350:
        print("TACTICAL BEACON GEOMETRY OK")
        current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
        quit()
    return false
''', encoding="utf-8")
        result = subprocess.run([os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720",
            "--path", str(ROOT / "apps/viewer/project"), "--script", str(driver), "--",
            "--eawr-game-root", GAME_ROOT, "--eawr-map", CORUSCANT, "--eawr-populate",
            "--eawr-map-camera-config", str(CAMERA), "--eawr-font-cache", str(self.cache),
            "--eawr-hud", "tactical", "--eawr-hud-faction", "rebel"],
            cwd=ROOT, capture_output=True, text=True, timeout=180)
        log = result.stdout + result.stderr
        (self.directory / "tactical-beacon-geometry.log").write_text(log, encoding="utf-8")
        print(log)
        self.assertEqual(result.returncode, 0, log)
        self.assertNotIn("Assertion failed", log)
        self.assertNotIn("SCRIPT ERROR", log)
        self.assertIn("TACTICAL BEACON GEOMETRY OK", log)

    def assert_hud_diagnostics(self, hud):
        self.assertEqual(hud["diagnostics"], [])

    def assert_shell(self, hud, faction):
        self.assert_hud_diagnostics(hud)
        self.assertEqual((hud["faction"], hud["shell_model"]), (faction, "i_tactical_controls.alo"))
        self.assertGreater(hud["faceplate_masks"], 0)
        self.assertEqual(len(hud["meshes"]), 3, hud["meshes"])
        for mesh in hud["meshes"]:
            self.assertTrue(mesh.endswith("(loaded)"), mesh)
        self.assertIn(FACEPLATES[faction], hud["meshes"][1])
        self.assertTrue(hud["meshes"][2].startswith("radar: "))
        self.assertEqual([entry.split(" (")[1] for entry in hud["options_textures"]], ["atlas)"] * 4)
        planet = hud["planet_name"]
        self.assertEqual((planet["text"], planet["source"], planet["text_id"]),
                         ("Coruscant", "text", "TEXT_OBJECT_STAR_SYSTEM_CORUSCANT"))
        self.assertEqual((planet["face"], planet["face_source"]), ("EmpireAtWar-Bold", "cache"))

    def assert_drawn_over_the_faceplate(self, hud, capture):
        # HCB-09a: the help button, the options button and the planet name lie on the faceplate. The report's rectangles hold
        # also when the faceplate covers them, so this reads the picture: their art and ink are gold, the plate is not.
        from PIL import Image

        def gold(pixel):
            red, green, blue = pixel
            return red > 130 and green > 100 and blue < 0.75 * red and red >= green

        rects = {"options": hud["options_rect"], "planet_name": hud["planet_rect"]}
        rects["help"] = next(entry["rect"] for entry in hud["panel_buttons"] if entry["name"] == "b_droid_help_tactical")
        shares = {}
        with Image.open(capture) as image:
            pixels = image.convert("RGB")
            for name, (x, y, width, height) in rects.items():
                box = pixels.crop((round(x), round(y), round(x + width), round(y + height)))
                data = [box.getpixel((column, row)) for row in range(box.height) for column in range(box.width)]
                shares[name] = sum(map(gold, data)) / len(data)
        # Drawn: about 0.6, 0.5 and 0.09. Covered: 0.
        for name, least in (("help", 0.25), ("options", 0.25), ("planet_name", 0.03)):
            self.assertGreater(shares[name], least, (name, shares, str(capture)))

    def test_the_help_and_options_buttons_and_the_planet_name_are_drawn(self):
        for faction in ("rebel", "empire", "underworld"):
            for resolution in ("1280x720", "1920x1080"):
                with self.subTest(faction=faction, resolution=resolution):
                    capture = self.directory / f"hud-order-{faction}-{resolution}.png"
                    result, _ = run(self, ["--eawr-ui-gallery", "--eawr-font-cache", str(self.cache), "--eawr-ui-hud", faction,
                                           "--eawr-capture", str(capture)], capture.with_suffix(".json"), resolution=resolution)
                    self.assert_drawn_over_the_faceplate(result["hud"], capture)

    def test_the_map_hud_draws_and_routes_clicks(self):
        report = self.directory / "hud-map-rebel.json"
        capture = self.directory / "hud-map-rebel.png"
        result, log = run(self, ["--eawr-map", CORUSCANT, "--eawr-populate", "--eawr-map-camera-config", str(CAMERA),
                                 "--eawr-font-cache", str(self.cache), "--eawr-hud", "tactical",
                                 "--eawr-hud-faction", "rebel", "--eawr-hud-probe", "--eawr-capture", str(capture)],
                          report)
        self.assertTrue(capture.is_file())
        hud = result["hud"]
        self.assert_shell(hud, "rebel")
        self.assert_drawn_over_the_faceplate(hud, capture)
        # UI-L1/UI-L2 at 1280x720: the shell's origin in the lower-left corner at 720/768.
        self.assertEqual(hud["viewport"], [1280, 720])
        self.assertEqual(hud["placement"], {"left": 0, "bottom": 720, "scale": 0.9375})
        # #349: button art keeps its texture's size around the component's bone:
        # b_option_t's 36 x 25 MT_CommandBar art centred on (217, 19), not its 24 x 24 mesh.
        for value, expected in zip(hud["options_rect"], [186.5625, 690.469, 33.75, 23.4375]):
            self.assertAlmostEqual(value, expected, places=2)
        # Only the 24 x 24 mesh (x 205..229) takes the pointer, as in FoC.
        hit_x, _, hit_width, hit_height = hud["options_hit_rect"]
        for value, expected in zip((hit_x, hit_width, hit_height), [192.1875, 22.5, 22.5]):
            self.assertAlmostEqual(value, expected, places=2)
        # The faceplate's time panel has divider lines in its texture that FoC
        # hides under four opaque buttons; their art covers the whole panel.
        panel = hud["panel_buttons"]
        self.assertEqual([(entry["name"], entry["origin"]) for entry in panel],
                         [("b_droid_help_tactical", "atlas"), ("b_story_arc_t", "atlas"),
                          ("b_play_pause_t", "atlas"), ("b_fast_forward_t", "atlas")])
        for value, expected in zip(panel[2]["rect"], [0.9375, 492.656, 33.75, 34.6875]):
            self.assertAlmostEqual(value, expected, places=2)
        rects = [entry["rect"] for entry in panel]
        for py in range(470, 527):
            for px in range(2, 56):
                self.assertTrue(any(x <= px <= x + w and y <= py <= y + h for x, y, w, h in rects), (px, py))
        self.assertEqual(hud["minimap_rect"], [13.5938, 546.094, 164.062, 164.062])
        # #455: the minimap control fills the radar mesh; without a battle it draws its backdrop grid
        # only, and the probe's minimap click is its one camera look.
        minimap = hud["minimap"]
        for value, expected in zip(minimap["rect"], hud["minimap_rect"]):
            self.assertAlmostEqual(value, expected, places=2)
        self.assertTrue(minimap["backdrop_drawn"], minimap)
        self.assertEqual((minimap["blips"], minimap["looks"], minimap["moves"]), (0, 1, 0), minimap)
        # Section 1.4: the rig measured the planet name's centre 495.5 px from the top.
        x, y, width, height = hud["planet_rect"]
        self.assertAlmostEqual(y + height / 2, 495.94, places=1)
        self.assertEqual(hud["planet_pixels"], 15)
        # UI-I1/UI-I2 through Godot's dispatch: the button and opaque art stop a
        # click, the sky and the transparent gap in the shell pass it on.
        probe = hud["probe"]
        self.assertTrue(probe["ran"])
        clicks = {click["name"]: click for click in probe["clicks"]}
        self.assertEqual(set(clicks), {"options", "sky", "minimap", "faceplate_art", "faceplate_gap",
                                       "options_inside_left", "options_inside_right",
                                       "options_overhang_left", "options_overhang_right"})
        expected = {"options": (True, 0, 1), "sky": (False, 1, 0), "minimap": (True, 0, 0),
                    "faceplate_art": (True, 0, 0), "faceplate_gap": (False, 1, 0),
                    "options_inside_left": (True, 0, 1), "options_inside_right": (True, 0, 1)}
        for name, (hit, world, button) in expected.items():
            click = clicks[name]
            self.assertEqual((click["hud_hit"], click["world"], click["button"]), (hit, world, button), click)
        # The art's overhang is not the button: the click goes where the hit mask
        # sends it (opaque faceplate stops it, a transparent pixel passes it on).
        for name in ("options_overhang_left", "options_overhang_right"):
            click = clicks[name]
            self.assertEqual(click["button"], 0, click)
            self.assertEqual(click["world"], 0 if click["hud_hit"] else 1, click)
        self.assertEqual(hud["options_presses"], 3)
        # #459: pause and fast forward are live toggle buttons with their four atlas textures; on a
        # map without a battle they are idle. The mesh (not the art) takes the pointer.
        time_panel = hud["time_panel"]
        self.assertEqual(len(time_panel["textures"]), 6, time_panel["textures"])
        for entry in time_panel["textures"]:
            self.assertTrue(entry.endswith("(atlas)"), entry)
        for name in ("pause", "fast_forward"):
            button = time_panel[name]
            self.assertEqual((button["pressed"], button["disabled"], button["presses"]), (False, False, 0))
        for value, expected in zip(time_panel["pause"]["rect"], panel[2]["rect"]):
            self.assertAlmostEqual(value, expected, places=2)
        # #453: no battle, no message.
        self.assertEqual(hud["battle_overlay"]["message"], None)
        self.assertEqual(hud["battle_overlay"]["end_panel"], None)
        self.assertNotIn("ERROR:", log)

    def test_every_faction_has_its_faceplate(self):
        for faction in ("empire", "underworld"):
            with self.subTest(faction=faction):
                result, _ = run(self, ["--eawr-ui-gallery", "--eawr-font-cache", str(self.cache),
                                       "--eawr-ui-hud", faction, "--eawr-capture",
                                       str(self.directory / f"hud-{faction}.png")],
                                self.directory / f"hud-{faction}.json", resolution="1280x720")
                self.assertEqual((result["status"], result["page"]), ("captured", "hud"))
                self.assert_shell(result["hud"], faction)

    def test_many_units_stack_on_the_cards(self):
        # #425: 30 made-up units overflow the 24 card slots, so the largest stack (14 X-wing
        # squadrons) collapses into one "x14" card; groups follow UnitAbilityType order and an
        # odd-sized group leaves the rest of its column blank.
        spec = ("Rebel_X-Wing_Squadron*14:SPOILER_LOCK@0.8,Y-Wing_Squadron*9:ION_CANNON_SHOT@0.45,"
                "Corellian_Corvette*4:TURBO@0.6~0.3,Nebulon_B_Frigate*3:DEFEND@0.9~1")
        capture = self.directory / "hud-cards-many.png"
        result, _ = run(self, ["--eawr-ui-gallery", "--eawr-font-cache", str(self.cache), "--eawr-ui-hud", "rebel",
                               "--eawr-ui-hud-cards", spec, "--eawr-capture", str(capture)],
                        self.directory / "hud-cards-many.json", resolution="1280x720")
        self.assertTrue(capture.is_file())
        hud = result["hud"]
        self.assert_hud_diagnostics(hud)
        cards = hud["unit_cards"]
        self.assertEqual((cards["slots"], cards["borders"]), (24, 12))
        drawn = {card["slot"]: card for card in cards["drawn"]}
        self.assertEqual(sorted(drawn), [0, 1, 2, 4, 5, 6, 7, *range(8, 17), 18])
        self.assertEqual([drawn[slot]["type"] for slot in (0, 4, 8, 18)],
                         ["Nebulon_B_Frigate", "Corellian_Corvette", "Y-Wing_Squadron", "Rebel_X-Wing_Squadron"])
        self.assertEqual((drawn[18]["stacked"], drawn[18]["count"]), (True, 14))
        self.assertFalse(any(card["stacked"] for slot, card in drawn.items() if slot != 18))
        self.assertEqual([drawn[slot]["health_level"] for slot in (0, 4, 8)], [9, 6, 5])
        for card in drawn.values():
            self.assertTrue(card["icon_drawn"], card)
        self.assertEqual(drawn[0]["icon"], "i_button_escort_frigate.tga")
        # A column is two slots: slot 1 sits under slot 0, slot 2 one column right.
        rects = cards["slot_rects"]
        self.assertAlmostEqual(rects[0][0], rects[1][0], places=2)
        self.assertGreater(rects[1][1], rects[0][1])
        self.assertGreater(rects[2][0], rects[0][0] + rects[0][2] * 0.9)

    def test_mixed_ship_types_keep_separate_stacks(self):
        # Retail FoC: Corvette and Gunboat share TURBO, but card stacking keys on type;
        # Y-wing and B-wing squadrons are both bombers with different abilities.
        spec = ("Corellian_Corvette*30:TURBO,Corellian_Gunboat*30:TURBO,"
                "Y-Wing_Squadron:ION_CANNON_SHOT,B-Wing_Squadron:SPOILER_LOCK")
        capture = self.directory / "hud-cards-mixed-types.png"
        result, _ = run(self, ["--eawr-ui-gallery", "--eawr-font-cache", str(self.cache), "--eawr-ui-hud", "rebel",
                               "--eawr-ui-hud-cards", spec, "--eawr-capture", str(capture)],
                        self.directory / "hud-cards-mixed-types.json", resolution="1280x720")
        self.assertTrue(capture.is_file())
        cards = result["hud"]["unit_cards"]
        drawn = {card["slot"]: card for card in cards["drawn"]}
        self.assertEqual(sorted(drawn), [0, 1, 2, 4])
        self.assertEqual([(drawn[slot]["type"], drawn[slot]["count"], drawn[slot]["stacked"])
                          for slot in (0, 1, 2, 4)],
                         [("Corellian_Corvette", 30, True), ("Corellian_Gunboat", 30, True),
                          ("Y-Wing_Squadron", 1, False), ("B-Wing_Squadron", 1, False)])
        self.assertEqual(cards["borders"], 12)  # the shell's border slots, including empty ones
        self.assertNotEqual(drawn[0]["icon"], drawn[1]["icon"])
        self.assertTrue(all(card["icon_drawn"] for card in drawn.values()), drawn)

    def test_card_bar_pixel_heights_match_in_both_rows(self):
        from PIL import Image

        # WSU-60: the atlas bars retain the same pixel height in every row,
        # including the owner's fractional HUD scale at 2574x1399.
        spec = "Nebulon_B_Frigate*2:NONE@1~1,Calamari_Cruiser*2:NONE@1~1"
        for resolution in ("1280x720", "1920x1080", "2574x1399"):
            with self.subTest(resolution=resolution):
                capture = self.directory / f"hud-card-bar-heights-{resolution}.png"
                result, _ = run(self, ["--eawr-ui-gallery", "--eawr-font-cache", str(self.cache),
                                       "--eawr-ui-hud", "rebel", "--eawr-ui-hud-cards", spec,
                                       "--eawr-capture", str(capture)],
                                capture.with_suffix(".json"), resolution=resolution)
                cards = result["hud"]["unit_cards"]["drawn"]
                self.assertEqual([card["slot"] for card in cards], [0, 1, 2, 3])
                with Image.open(capture) as image:
                    pixels = image.convert("RGB")
                    heights = {"health_rect": [], "shield_rect": []}
                    for card in cards:
                        for key in heights:
                            rect = card[key]
                            self.assertTrue(all(value == int(value) for value in rect), rect)
                            x, y, width, height = map(int, rect)
                            # Sample the rendered fill through its centre. Counting
                            # actual coloured rows catches row-dependent rasterisation.
                            column = [pixels.getpixel((x + width // 2, row))
                                      for row in range(y - 2, y + height + 2)]
                            coloured = [g > r * 1.1 and g > b * 1.5 if key == "health_rect"
                                        else b > r * 1.5 and b > g * 1.2
                                        for r, g, b in column]
                            self.assertGreater(sum(coloured), 0, (key, rect, column))
                            heights[key].append(sum(coloured))
                    for key, values in heights.items():
                        self.assertEqual(len(set(values)), 1, (resolution, key, values))
                    self.assertEqual(heights["health_rect"], heights["shield_rect"])

    def test_the_hud_scales_to_1080_lines(self):
        result, _ = run(self, ["--eawr-ui-gallery", "--eawr-font-cache", str(self.cache), "--eawr-ui-hud", "rebel",
                               "--eawr-capture", str(self.directory / "hud-1080.png")],
                        self.directory / "hud-1080.json", resolution="1920x1080")
        hud = result["hud"]
        self.assert_shell(hud, "rebel")
        # A window as high as the desktop gets a clamped client (1920x1061 on the
        # rig, docs/ui/ui-layer.md 1.4); the HUD lays out for the viewport it has.
        width, lines = hud["viewport"]
        self.assertEqual(width, 1920)
        self.assertTrue(1040 <= lines <= 1080, lines)
        # D4: a client wider than 16:9 (1920x1061) centres a 16:9 safe area, 17 px in.
        self.assertAlmostEqual(hud["placement"]["left"], max(0.0, (width - lines * 16 / 9) / 2), places=3)
        self.assertAlmostEqual(hud["placement"]["scale"], lines / 768, places=4)
        # UI-F1: EaW-Bold 10 pt is 23 px at 1080 and at 1061 lines.
        self.assertEqual(hud["planet_pixels"], (96 * lines // 600) * 10 // 72)
        x, y, width, height = hud["planet_rect"]
        self.assertAlmostEqual(y + height / 2, lines - 239.0 * lines / 768, places=1)


if __name__ == "__main__":
    unittest.main()
