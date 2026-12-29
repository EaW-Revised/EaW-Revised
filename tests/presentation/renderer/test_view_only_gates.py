"""#8182: a watched (view-only) battle view issues no order and shows no order control.

The viewer cannot run headless here, so each gate is pinned at the function that would issue the order: the body of every
order entry point must test the view-only flag before it does anything. Dropping one gate fails the test of that entry point.
"""
import pathlib
import re
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/presentation/renderer"))


def source_text(path: str) -> str:
    """The one physical file (positional lookups need a single member, not a move bundle)."""
    return (ROOT / path).read_text(encoding="utf-8")


ECONOMY = "apps/viewer/src/live_session_economy.cpp"
VIEW_HEADER = "apps/viewer/src/live_session_view.hpp"
INPUT_COMMANDS = "apps/viewer/src/battle_input_commands.cpp"
INPUT_PRODUCTION = "apps/viewer/src/battle_input_production.cpp"
INPUT_HEADER = "apps/viewer/src/battle_input.hpp"
INPUT = "apps/viewer/src/battle_input.cpp"
HUD = "src/presentation/godot/ui/tactical_hud.cpp"
MAP_HUD = "apps/viewer/src/map_mode_hud.cpp"
HANDOFF = "apps/viewer/src/galactic/galactic_handoff.cpp"
FRAME = "apps/viewer/src/live_session_frame.cpp"
MAP_READY = "apps/viewer/src/map_mode_ready.cpp"


def body(path: str, signature: str, length: int = 900) -> str:
    """The first `length` characters from a function's signature: its opening statements."""
    text = source_text(path)
    start = text.index(signature)
    return text[start:start + length]


class BattleLoadHudOrders(unittest.TestCase):
    """#12890: Begin can close the order gate after the HUD read its frame."""
    base = "apps/viewer/src/galactic/"

    def test_ground_defaults_retry_until_dispatched(self):
        dispatch = body(self.base + "galactic_hud.cpp", "void GalacticMode::State::submit_order(")
        self.assertIn("OrderDispatch::sent", dispatch)
        self.assertLess(dispatch.index("OrderDispatch::held"), dispatch.index("if (!game"))
        self.assertLess(dispatch.index("game->submit("), dispatch.index("OrderDispatch::sent"))
        defaults = body(self.base + "galactic_radar_hud.cpp", "if (!detail_defaults_sent", 1300)
        self.assertNotIn("detail_defaults_sent = true;", defaults)
        self.assertIn("entries.empty()", defaults)
        self.assertLess(defaults.index("SetGroundLayout"), defaults.index("detail_defaults_sent = result != OrderDispatch::held"))
        self.assertIn("if (result == OrderDispatch::sent) ++submitted_orders;", defaults)

    def test_corruption_notice_survives_begin_and_unchanged_menu(self):
        update = body(self.base + "corruption_hud.cpp", "void GalacticMode::State::update_corruption_hud()", 5500)
        self.assertIn("send_open_notice();", update)
        retry = update.index("send_open_notice();")
        self.assertLess(retry, update.index("if (!changed &&"))
        self.assertIn("CorruptionDialogOpened{*state.pending_notice}", update[:retry])
        self.assertLess(update.index("if (result == OrderDispatch::held) return;"), update.index("state.pending_notice.reset()"))
        self.assertLess(update.index("state.pending_notice.reset()"), update.index("++state.open_notices_submitted"))
        opening = update[update.index("if (opening && !state.notified"):]
        self.assertLess(opening.index("state.pending_notice = state.facts->planet"), opening.index("send_open_notice();"))


class ViewOnlyGates(unittest.TestCase):
    def assert_gated(self, path: str, signature: str, window: int = 420):
        opening = body(path, signature, window)
        self.assertIn("view_only", opening, f"{signature} must test the view-only flag first")

    def test_every_live_session_order_entry_point_is_gated(self):
        for signature in (
            "bool LiveSessionView::can_control(const tactical::TacticalInstance& instance) const noexcept {",
            "bool LiveSessionView::sell_pad_structure(",
            "bool LiveSessionView::repair_hardpoint(",
            "bool LiveSessionView::buy(",
            "bool LiveSessionView::cancel_build(",
            "bool LiveSessionView::rotate_reinforcement(",
            "bool LiveSessionView::reinforce(",
            "bool LiveSessionView::select_campaign_reinforcement(",
            "bool LiveSessionView::special_fire(",
            "bool LiveSessionView::superweapon_request(",
        ):
            with self.subTest(signature=signature):
                self.assert_gated(ECONOMY, signature, 260)
        with self.subTest(signature="Abilities::request"):
            self.assert_gated(ECONOMY, "void LiveSessionView::Abilities::request(", 520)

    def test_beacon_is_gated_at_the_view(self):
        self.assert_gated(VIEW_HEADER, "bool place_beacon(", 220)

    def test_battle_input_order_entry_points_are_gated(self):
        for path, signature in (
            (INPUT_COMMANDS, "bool BattleInput::input("),
            (INPUT_COMMANDS, "bool BattleInput::key("),
            (INPUT_COMMANDS, "bool BattleInput::minimap_move("),
            (INPUT_PRODUCTION, "void BattleInput::begin_placement("),
            (INPUT_HEADER, "void placement_drop("),
        ):
            with self.subTest(signature=signature):
                self.assert_gated(path, signature, 520)
        # No unit of a watched view is commandable or a build pad.
        self.assertIn("!live.view_only()", source_text(INPUT))

    def test_watched_input_tracks_hover_and_inspects_without_ordering(self):
        opening = body(INPUT_COMMANDS, "bool BattleInput::input(", 4000)
        branch = opening[opening.index("if (live.view_only())"):opening.index("if (const auto* modified")]
        self.assertIn("InputEventMouseMotion", branch)
        self.assertIn("pointer_ =", branch)
        self.assertIn("ui::pick_unit", branch)
        self.assertIn("inspect_ = picked", branch)
        self.assertIn("refresh_cards(live)", branch)
        self.assertNotIn("world_command", branch)
        self.assertNotIn("right_release", branch)
        self.assertIn("set_world_hover", source_text(MAP_HUD))

    def test_hud_hides_every_order_control_including_the_gift_control(self):
        gift = body(HUD, "void TacticalHud::set_gift(", 1500)
        self.assertIn("state.view_only ||", gift, "set_gift must not re-show the gift control in a watched view")
        hide = body(HUD, "void TacticalHud::set_view_only(", 900)
        for control in ("order_buttons", "special_button", "retreat_button", "beacon_button", "gift_button",
                        "heroes", "abilities", "production", "pause_button", "fast_forward_button"):
            self.assertIn(control, hide)
        self.assertNotIn("state.cards,", hide)
        text = source_text(MAP_HUD)
        for signature in ("void MapMode::State::sync_cards() {", "void MapMode::State::sync_production() {",
                          "void MapMode::State::sync_battle_hud() {"):
            self.assertIn("ViewOnlyApply<State>", body(MAP_HUD, signature, 200))
        self.assertIn("hud->set_view_only(true)", text)
        self.assertIn("hud->set_time_view({!live_session->view_only() && time.paused()", text)

    def test_spectator_clock_shortcuts_are_gated(self):
        for signature in ("void LiveSessionView::press_pause()", "bool LiveSessionView::request_speed(",
                          "void LiveSessionView::press_fast_forward()", "void LiveSessionView::resume()"):
            with self.subTest(signature=signature):
                self.assert_gated(FRAME, signature, 160)

    def test_spectator_gets_no_battle_result_notice(self):
        text = source_text(MAP_HUD)
        self.assertIn("if (results_shown && !live_session->view_only())", text)
        self.assertIn("if (!live_session->view_only())\n        hud->set_battle(", text)

    def test_only_a_spectating_seat_gets_a_view_only_battle(self):
        self.assertIn("map.borrowed_view_only = spectating;", source_text(HANDOFF))
        self.assertIn("state.live_options.view_only = state.options.borrowed_view_only;", source_text(MAP_READY))


class BattleLoadGate(unittest.TestCase):
    """#12690: between the accepted Begin and the battle view the galaxy map takes no input and sends no order.

    The rule itself runs in galactic_live_battle_dialog; the viewer cannot run here, so its use is pinned at each entry point.
    """
    MODE = "apps/viewer/src/galactic/galactic_mode.cpp"
    HUD = "apps/viewer/src/galactic/galactic_hud.cpp"
    HOST = "apps/viewer/src/viewer_host_camera_setup.cpp"

    def test_the_host_asks_the_gate_before_the_hud_and_the_map(self):
        text = source_text(self.HOST)
        taken = text[text.index("void ViewerHost::_input("):text.index("void ViewerHost::_unhandled_input(")]
        gate = taken.index("galactic_mode_->battle_load_takes(event)")
        self.assertIn("set_input_as_handled();\n        return;", taken[gate:gate + 200])
        self.assertLess(taken.index("chat->handle_key("), gate, "the match chat keeps its keys")
        for later in ("story_lock_drops(event)", "galactic_mode_->observe_pointer(event)", "route_world_input(event)"):
            self.assertLess(gate, taken.index(later), later)

    def test_every_player_order_asks_the_newest_publication(self):
        for path, signature in (
            (self.HUD, "void GalacticMode::State::submit_order("),
            (self.HUD, "void GalacticMode::State::submit_orders("),
            (self.MODE, "void GalacticMode::State::submit_strategic_speed("),
            (self.MODE, "void GalacticMode::State::request_pause("),
            (self.MODE, "bool GalacticMode::State::merge_home_fleets("),
            (self.MODE, "    bool submit(std::vector<sim::galactic::CommandPayload> commands) override {"),
            (self.MODE, "    bool set_speed(const sim::math::Fixed factor) override {"),
        ):
            with self.subTest(signature=signature):
                text = body(path, signature, 4000)
                opening = text[:text.index("\n}\n" if not signature.startswith(" ") else "\n    }\n")]
                self.assertIn("battle_load_holds_orders()", opening)
                sends = [opening.index(send) for send in ("game->submit", "submit_strategic_speed(factor);") if send in opening]
                self.assertLess(opening.index("battle_load_holds_orders()"), min(sends))

    def test_the_command_bar_the_menus_and_the_polled_pointer_are_closed(self):
        self.assertIn("battle_load_closes_input() && !command_presses.forced_press()",
                      body(self.HUD, "void GalacticMode::State::press_command_control(", 500))
        self.assertIn("battle_load_closes_input()",
                      body("apps/viewer/src/galactic/galactic_save.cpp", "void GalacticSaveControls::open() {", 300))
        self.assertIn("state.loading || state.battle_load_closes_input()",
                      body(self.MODE, "static bool pointer_confine_allowed(", 900))
        for name in ("story_summary_widget.cpp", "reference_pages_widget.cpp"):
            text = source_text("apps/viewer/src/galactic/" + name)
            polled = [line for line in text.splitlines() if 'is_action_just_pressed("ui_cancel")' in line]
            self.assertEqual(len(polled), 1, name)
            self.assertIn("!state.battle_load_closes_input()", polled[0])

    def test_the_gate_follows_the_publication_and_opens_after_a_failed_load(self):
        rule = body(self.MODE, "bool GalacticMode::State::battle_load_holds_orders() const {", 600)
        self.assertIn("tactical || !failure.empty()) return false;", rule)
        self.assertIn("battle_load_closes_galaxy(frame", rule)
        self.assertIn("failed_presentation_conflict);", rule)
        process = body(self.MODE, "std::optional<int> GalacticMode::process(", 4000)
        self.assertIn("state.battle_load_closed = load_closed;", process)
        closing = process[process.index("if (load_closing) {"):]
        self.assertIn("cancel_input();", closing[:300])
        self.assertIn("gui_release_focus();", closing[:450])
        # One writer: nothing else can leave the map closed.
        writers = [path.name for path in (ROOT / "apps/viewer/src").rglob("*.[ch]pp")
                   if re.search(r"battle_load_closed = ", path.read_text(encoding="utf-8"))]
        self.assertEqual(writers, ["galactic_mode.cpp"])


class DrawnFrameWork(unittest.TestCase):
    def test_no_drawn_frame_copies_the_whole_battle(self):
        """#12687: the retreat camera copied every unit table of the battle on each drawn frame. Only the hand-off may."""
        self.assertIn("LiveSessionView::prepared_battle() const", source_text("apps/viewer/src/live_session_prepare.cpp"))
        callers = {path.name for path in (ROOT / "apps/viewer/src").rglob("*.cpp")
                   if re.search(r"(?:->|\.)prepared_battle\(\)", path.read_text(encoding="utf-8"))}
        self.assertEqual(callers, {"galactic_handoff.cpp"})

if __name__ == "__main__":
    unittest.main()
