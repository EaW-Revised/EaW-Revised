"""Galactic conquest from the single-player menu (MNU-34, FES-13, docs/ui/menu-screens.md).

Source contracts always run. The GPU case (`--eawr-front-end-test-campaign start`) needs the viewer
lane and the installed game: main menu -> single player -> custom campaign -> a row -> Start ->
the galactic mode ready with the chosen campaign entry.
"""

import json
import os
import pathlib
import re
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/presentation/renderer"))

import test_front_end as front  # noqa: E402

SRC = ROOT / "apps/viewer/src"
RUNTIME = os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST")
GAME_ROOT = os.environ.get("EAWR_EAW_GAME_ROOT")

RELEASED = re.compile(r"EAWR front end released menu images: (\d+) bytes")
STARTED = re.compile(r"EAWR front end campaign started: (.+?); faction (.+?); difficulty (\w+)")
SUMMARY = re.compile(
    r"EAWR front end campaign (opened|selected): rows (\d+); factions (\d+); row (\S+); faction (.+?); "
    r"difficulty (\w+); start (\w+); options (\w+)")


class CampaignEntryContracts(unittest.TestCase):
    """The hand-off order and the data-driven lists, read from the sources."""

    def test_start_stops_the_demo_battle_before_the_launcher(self):
        source = (SRC / "front_end_mode.cpp").read_text(encoding="utf-8")
        start = source.split("void FrontEndMode::State::start_campaign(", 1)[1].split("\n}\n", 1)[0]
        self.assertLess(start.index('stop_attract("campaign start")'), start.index("options.campaign_launcher("))
        self.assertIn("begin_campaign();", start)
        self.assertIn("show_notice(", start, "a refused start is told to the player")
        restore = source.split("std::string FrontEndMode::State::restore_saved(", 1)[1].split("\n}\n", 1)[0]
        self.assertLess(restore.index('stop_attract("saved game restore")'), restore.index("options.saved_game_launcher("))

    def test_menu_images_are_released_before_every_campaign_hand_over(self):
        # #8590: the setup screen and the settings screen's prewarm each kept the decoded UI atlas page (~200 MiB each)
        # alive behind the campaign. Every start path releases them before the campaign builds.
        source = (SRC / "front_end_mode.cpp").read_text(encoding="utf-8")
        start = source.split("void FrontEndMode::State::start_campaign(", 1)[1].split("\n}\n", 1)[0]
        self.assertLess(start.index("release_for_campaign();"), start.index("options.campaign_launcher("))
        restore = source.split("std::string FrontEndMode::State::restore_saved(", 1)[1].split("\n}\n", 1)[0]
        self.assertLess(restore.index("release_for_campaign();"), restore.index("options.saved_game_launcher("))
        host = source.split("void FrontEndMode::campaign_started_by_host() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("release_for_campaign();", host)
        release = source.split("void FrontEndMode::State::release_for_campaign() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("setup->release_for_campaign()", release)
        self.assertIn("options_screen->release_images()", release)
        self.assertIn("EAWR front end released menu images: ", release)
        setup = (SRC / "skirmish_setup_mode.cpp").read_text(encoding="utf-8")
        self.assertIn("state_->textures->release_images()", setup)
        options = (SRC / "options_screen.cpp").read_text(encoding="utf-8")
        shown = options.split("std::uint64_t EawrOptionsScreen::release_images() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("if (shown_", shown, "a settings screen the player has open is never trimmed")

    def test_released_atlas_page_is_read_again_on_demand(self):
        # The rebuild on return to the menu: a slot that needs the page after the release reloads it from the filesystem.
        textures = (ROOT / "src/presentation/godot/ui/theme_builder.cpp").read_text(encoding="utf-8")
        texture = textures.split("Ref<Texture2D> UiTextures::texture(", 1)[1].split("\nThemeBuildTask::", 1)[0]
        self.assertLess(texture.index("reload_page()"), texture.index("atlas_page = page()"))
        self.assertIn("textures->mtd_path_ = std::string(mtd_path);", textures)
        release = textures.split("std::uint64_t UiTextures::release_images() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("page_.reset();", release)
        self.assertIn("!mtd_path_.empty()", release, "a private page with no file to read it back from stays")

    def test_released_page_is_not_read_again_for_a_slot_that_was_cut_before(self):
        # #8590 follow-up: a slot already in cache_ is answered before the page (or a standalone picture) is read again,
        # so the first screen opened after a campaign does not pay the page decode for art it already has.
        textures = (ROOT / "src/presentation/godot/ui/theme_builder.cpp").read_text(encoding="utf-8")
        texture = textures.split("Ref<Texture2D> UiTextures::texture(", 1)[1].split("\nThemeBuildTask::", 1)[0]
        atlas = texture.split("if (slot.origin == model::TextureOrigin::atlas) {", 1)[1].split("} else if (slot.origin", 1)[0]
        self.assertLess(atlas.index("cache_.find(sized_key("), atlas.index("reload_page()"))
        standalone = texture.split("slot.origin == model::TextureOrigin::standalone) {", 1)[1]
        self.assertLess(standalone.index("standalone_size_.find("), standalone.index("assets::load_texture("))
        self.assertIn("standalone_size_[slot.logical_path]", standalone)
        release = textures.split("std::uint64_t UiTextures::release_images() {", 1)[1].split("\n}\n", 1)[0]
        self.assertNotIn("standalone_size_", release, "the kept sizes are what answer a cached slot after the release")

    def test_a_finished_theme_keeps_no_picture_pixels(self):
        # The pixels of a standalone picture are needed until its texture exists. Another size takes them back from the card.
        textures = (ROOT / "src/presentation/godot/ui/theme_builder.cpp").read_text(encoding="utf-8")
        step = textures.split("bool ThemeBuildTask::step() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("textures_.release_pictures();", step)
        texture = textures.split("Ref<Texture2D> UiTextures::texture(", 1)[1].split("\nThemeBuildTask::", 1)[0]
        self.assertLess(texture.index("picture_index().find("), texture.index("assets::load_texture("))
        self.assertLess(texture.index("->get_image()"), texture.index("assets::load_texture("))
        self.assertIn("picture_index().add(", texture)

    def test_no_dialog_skin_is_drawn_from_the_battle_notice_theme(self):
        # The HUD's own theme leaves out the dialogs' pictures (theme variations). A control that names a variation must
        # therefore have a theme of its own: the ones under the HUD are made by the dialog builder or by the results dialog.
        ui = ROOT / "src/presentation/godot/ui"
        build = (ui / "tactical_hud_build.cpp").read_text(encoding="utf-8")
        self.assertIn("for (model::ThemeStyle& style : notice_theme.variations) style.textures.clear();", build)
        for source in [*ui.glob("tactical_hud*.cpp"), *SRC.glob("map_mode*.cpp")]:
            self.assertNotIn("set_theme_type_variation(", source.read_text(encoding="utf-8"), source.name)
        overlay = (ui / "battle_overlay.cpp").read_text(encoding="utf-8")
        self.assertEqual(overlay.count("set_theme_type_variation("), 1)
        self.assertIn("result_dialog_->frame->add_child(bar);", overlay, "the results scroll bar uses the results dialog's theme")

    def test_lan_lobby_and_host_started_campaign_release_before_the_build(self):
        setup = (SRC / "skirmish_setup_mode.cpp").read_text(encoding="utf-8")
        release = setup.split("std::uint64_t SkirmishSetupMode::release_for_campaign() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("online_screen->release_images()", release)
        lobby = (SRC / "lan_lobby_screen.cpp").read_text(encoding="utf-8")
        self.assertIn("resources_->textures->release_images()", lobby.split("std::uint64_t EawrLanLobby::release_images() {", 1)[1])
        process = (SRC / "viewer_host_process.cpp").read_text(encoding="utf-8")
        launch = process.split("if (auto launch = lan->take_galactic_launch()) {", 1)[1].split("return;", 1)[0]
        self.assertLess(launch.index("release_menu_images()"), launch.index("std::make_unique<GalacticMode>"),
                        "the lobby's launch releases before the campaign is built, not after")

    def test_host_wires_the_campaign_launcher_to_the_galactic_mode(self):
        host = (SRC / "viewer_host_ready.cpp").read_text(encoding="utf-8")
        self.assertIn("front_options.campaign_launcher", host)
        self.assertIn("campaign_options.campaign = request.campaign;", host)
        self.assertIn("front_options.saved_game_launcher", host)

    def test_menu_campaign_uses_the_shared_galactic_command_line_parser(self):
        host = (SRC / "viewer_host_ready.cpp").read_text(encoding="utf-8")
        for launcher in ("campaign_launcher", "saved_game_launcher"):
            body = host.split("front_options." + launcher + " =", 1)[1].split("\n        };", 1)[0]
            self.assertIn("GalacticMode::from_command_line()", body)
            self.assertIn("start_galactic(std::move(campaign_options))", body)

    def test_a_chosen_save_is_read_alone(self):
        # #6490: loading one save must not read and check every other one again.
        host = (SRC / "viewer_host_ready.cpp").read_text(encoding="utf-8")
        restore = host.split("front_options.saved_game_launcher =", 1)[1].split("\n        };", 1)[0]
        self.assertIn("platform::read_save_slot(", restore)
        self.assertNotIn("list_saved_games(", restore)

    def test_restore_shares_the_menu_content_behind_the_chain_guard(self):
        # #8577: a second Vfs + catalogue copy for a restore stayed resident beside the menu's (~2.2 GB).
        host = (SRC / "viewer_host_ready.cpp").read_text(encoding="utf-8")
        restore = host.split("front_options.saved_game_launcher =", 1)[1].split("\n        };", 1)[0]
        self.assertIn("campaign_options.setup_content = skirmish_setup_->content();", restore)
        self.assertIn('has("--eawr-gc-fresh-content")', restore, "the paired fresh path stays selectable")
        scene = (SRC / "galactic/galactic_scene.cpp").read_text(encoding="utf-8")
        mount = scene.split("bool GalacticMode::State::mount()", 1)[1].split("\nbool ", 1)[0]
        self.assertNotIn("restore_save", mount, "the chain-match guard decides, not the start kind")
        self.assertNotIn("lan_start", mount, "a lobby launch takes the content too")
        self.assertIn("setup.matches_chain(", mount)

    def test_lobby_launch_takes_the_lobby_content(self):
        host = (SRC / "viewer_host_process.cpp").read_text(encoding="utf-8")
        launch = host.split("lan->take_galactic_launch()", 1)[1].split("std::make_unique<GalacticMode>", 1)[0]
        self.assertIn("campaign_options.setup_content = skirmish_setup_->content();", launch)
        self.assertIn('has("--eawr-gc-fresh-content")', launch)

    def test_content_chain_mismatch_falls_through_to_fresh_mount(self):
        scene = (SRC / "galactic/galactic_scene.cpp").read_text(encoding="utf-8")
        mount = scene.split("bool GalacticMode::State::mount()", 1)[1].split("\nbool ", 1)[0]
        reuse = mount.split("if (setup.matches_chain(", 1)[1]
        self.assertLess(reuse.index("return true;"), reuse.index('trace.mark("gc.mount.content_chain_mismatch")'))
        self.assertLess(reuse.index('trace.mark("gc.mount.content_chain_mismatch")'), reuse.index("vfs::Vfs::mount(specs)"))
        self.assertNotIn("return", reuse.split('trace.mark("gc.mount.content_chain_mismatch")', 1)[1]
                         .split("vfs::Vfs::mount(specs)", 1)[0])

    def test_lists_come_from_the_data(self):
        screen = (SRC / "campaign_setup_screen.cpp").read_text(encoding="utf-8")
        self.assertTrue("load_galactic_data(" in screen or "shared_galactic_data(" in screen)  # #11185 shares the load
        self.assertIn("tables_->campaigns", screen)
        self.assertIn("tables_->factions", screen)
        # #8614: the staging screen and the tutorial picker keep the one shared load, not a deep copy each.
        header = (SRC / "campaign_setup_screen.hpp").read_text(encoding="utf-8")
        self.assertIn("std::shared_ptr<const data::galactic::GalacticData> tables_;", header)
        self.assertNotIn("*loaded.value()", screen)
        model = (ROOT / "src/presentation/ui/campaign_setup.cpp").read_text(encoding="utf-8")
        # No campaign, set or faction name is spelt in the model or the screen.
        for name in ("Sandbox", "Underworld", "Rebel", "Empire", "Consortium", "Zann"):
            self.assertNotIn(name, model)
            self.assertNotIn(name, screen)

    def test_each_campaign_dialog_build_has_its_own_timeline_mark(self):
        shell = (SRC / "front_end_mode.cpp").read_text(encoding="utf-8")
        for name in ("campaign", "tutorial", "story"):  # #8614
            build = shell.split(f"state.build_{name}_screen();\n", 1)[1]
            self.assertTrue(build.lstrip().startswith(f'MenuTimeline::mark("fe_{name}_screen");'), name)

    def test_screen_follows_the_staging_dialog(self):
        screen = (SRC / "campaign_setup_screen.cpp").read_text(encoding="utf-8")
        for control in ("IDC_STAGING_MAP_LIST", "IDC_FACTION_COMBO", "IDC_PLAY_BUTTON", "IDC_CANCEL_BUTTON",
                        "IDC_SELECT_OPTIONS", "IDC_RADIO_CUSTOM_EASY", "IDC_RADIO_CUSTOM_MEDIUM",
                        "IDC_RADIO_CUSTOM_HARD", "IDC_CAMPAIGN_DESCRIPTION", "IDC_SELECT_CUSTOM_MAPS"):
            self.assertIn(control, screen)
        self.assertIn("model::Placement::centre", screen)

    def test_story_selection_opens_and_continue_stays_disabled(self):
        rules = (ROOT / "src/presentation/ui/front_end.cpp").read_text(encoding="utf-8")
        story = rules.split('"IDC_NEW_CAMPAIGN_BUTTON"', 1)[1].split("},", 1)[0]
        self.assertIn("S::story_selection", story)  # WGP-72
        selection = (SRC / "story_selection_screen.cpp").read_text(encoding="utf-8")
        for control in ("IDC_RADIO_EASY", "IDC_RADIO_MEDIUM", "IDC_RADIO_HARD", "IDC_MAIN_CAMPAIGN_START",
                        "IDC_CANCEL_BUTTON", "IDC_DIALOG_CLOSE_BUTTON", "IDC_LOAD_FACTION_A_PROGRESS"):
            self.assertIn(control, selection)
        # The retail dialog has no Continue control: the shell adds none (continuing is Load Game).
        shell = (SRC / "front_end_mode.cpp").read_text(encoding="utf-8")
        self.assertNotIn("inject_continue", shell)


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the viewer GPU lane and installed game data")
class CampaignFromMenuGpu(unittest.TestCase):
    def test_faction_combo_keeps_resource_width_for_long_names(self):
        # Exercise the real staging control after it opens, including Godot's minimum-size propagation.
        output = pathlib.Path(tempfile.mkdtemp(prefix="front-end-campaign-combo-"))
        driver = output / "combo.gd"
        driver.write_text(r'''extends SceneTree
func _initialize(): call_deferred("run")
func run():
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    var combo = null
    for i in range(1200):
        await process_frame
        combo = root.find_child("IDC_FACTION_COMBO", true, false)
        if combo != null and combo.is_visible_in_tree(): break
    if combo == null or not combo.is_visible_in_tree():
        print("CAMPAIGN COMBO missing")
        quit(2)
        return
    await RenderingServer.frame_post_draw
    for arg in OS.get_cmdline_user_args():
        if arg.begins_with("--combo-shot="):
            root.get_texture().get_image().save_png(arg.trim_prefix("--combo-shot=").get_base_dir().path_join("initial.png"))
    combo.clear()
    combo.add_item("A")
    combo.size = Vector2(160, combo.size.y)
    await process_frame
    var before = combo.size.x
    combo.add_item("A deliberately very long faction display name that must not enlarge the control")
    combo.select(1)
    await process_frame
    await RenderingServer.frame_post_draw
    var after = combo.size.x
    var args = OS.get_cmdline_user_args()
    for arg in args:
        if arg.begins_with("--combo-shot="):
            root.get_texture().get_image().save_png(arg.trim_prefix("--combo-shot="))
    print("CAMPAIGN COMBO width ", before, " ", after)
    quit(0 if abs(after - before) < 0.1 else 3)
''', encoding="utf-8")
        result, _ = front.run_front_end(output, "combo", (
            "--eawr-front-end-test-campaign", "start", "--eawr-attract", "off", "--eawr-audio", "off",
            "--combo-shot=" + str(output / "combo.png"),
            *(("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"]) if os.environ.get("EAWR_JOB_GC_COMBO_TEST_MOD") else ())),
            engine=("--script", str(driver)),
            scripted=True, with_capture=False)
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        self.assertIn("CAMPAIGN COMBO width", result.stdout)
        self.assertTrue((output / "combo.png").is_file())
        self.assertTrue((output / "initial.png").is_file())

    def test_faction_popup_stays_inside_the_dialog(self):
        # #5451: "Choose your side" lists every playable faction and scrolls; the popup is bounded by the
        # authored list budget (UI-COMBO-01) and sits inside the dialog frame instead of spilling out of it.
        self.check_faction_popup(())

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "needs the Remake chain on the host (--needs-mod)")
    def test_faction_popup_stays_inside_the_dialog_on_the_remake_chain(self):
        # The Remake's staging dialog writes the faction combo without WS_VSCROLL (and 150 units high in the
        # middle layer): the list budget still comes from the rectangle, as in the original.
        self.check_faction_popup(("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"]))

    def test_side_list_follows_the_faction_table_order(self):
        # #5451 (WGP-40a): the side drop-down holds every playable faction in the faction table's own order, not
        # sorted by display name. Stock FoC (English text): Rebel, Empire, Underworld; sorted it would open with the
        # Empire's caption.
        items = self.read_side_list(())
        self.assertEqual(len(items), 3, items)
        self.assertNotEqual(items, sorted(items, key=str.lower), "the side list is sorted by display name: %s" % items)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "needs the Remake chain on the host (--needs-mod)")
    def test_side_list_on_the_remake_chain_keeps_blank_rows(self):
        # The Remake chain's faction table has playable factions without display text (the Dummy factions and some
        # minors). Retail (owner capture) lists Rebellion, Empire, Criminal Underworld, Separatist Holdouts and
        # Republic Hardliners first and the blank rows after the named sides: nothing is capped or dropped.
        items = self.read_side_list(("--eawr-mod-root", os.environ["EAWR_REMAKE_MOD_ROOT"]))
        self.assertGreaterEqual(len(items), 20, items)
        self.assertEqual(items[:5], ["Rebellion", "Empire", "Criminal Underworld", "Separatist Holdouts",
                                     "Republic Hardliners"], items)
        blanks = [index for index, text in enumerate(items) if not text]
        self.assertGreaterEqual(len(blanks), 3, "the captionless playable sides are blank rows: %s" % items)
        self.assertEqual(blanks, list(range(len(items) - len(blanks), len(items))),
                         "the blank rows come after every named side: %s" % items)

    def read_side_list(self, extra):
        output = pathlib.Path(tempfile.mkdtemp(prefix="front-end-campaign-sides-"))
        driver = output / "sides.gd"
        driver.write_text(r'''extends SceneTree
func _initialize(): call_deferred("run")
func run():
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    var combo = null
    for i in range(1200):
        await process_frame
        combo = root.find_child("IDC_FACTION_COMBO", true, false)
        if combo != null and combo.is_visible_in_tree(): break
    if combo == null or not combo.is_visible_in_tree():
        print("CAMPAIGN SIDES missing")
        quit(2)
        return
    var items = []
    for i in range(combo.item_count):
        items.append(combo.get_item_text(i))
    print("CAMPAIGN SIDES ", JSON.stringify(items))
    quit(0)
''', encoding="utf-8")
        result, _ = front.run_front_end(output, "sides", (
            "--eawr-front-end-test-campaign", "start", "--eawr-attract", "off", "--eawr-audio", "off", *extra),
            engine=("--script", str(driver)), scripted=True, with_capture=False)
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        line = re.search(r"CAMPAIGN SIDES (\[.*\])", result.stdout)
        self.assertIsNotNone(line, result.stdout[-6000:])
        return json.loads(line.group(1))

    def check_faction_popup(self, extra):
        output = pathlib.Path(tempfile.mkdtemp(prefix="front-end-campaign-popup-"))
        driver = output / "popup.gd"
        driver.write_text(r'''extends SceneTree
func _initialize(): call_deferred("run")
func run():
    var scene = load("res://main.tscn").instantiate()
    root.add_child(scene)
    current_scene = scene
    var combo = null
    for i in range(1200):
        await process_frame
        combo = root.find_child("IDC_FACTION_COMBO", true, false)
        if combo != null and combo.is_visible_in_tree(): break
    if combo == null or not combo.is_visible_in_tree():
        print("CAMPAIGN POPUP missing")
        quit(2)
        return
    var frame = combo
    while frame != null and frame.name != "IDD_CUSTOM_CAMPAIGN_STAGING_DIALOG":
        frame = frame.get_parent()
    var popup = combo.get_popup()
    # The menu's own flow races this script, so each popup is read as soon as it is up.
    var report = {}
    for count in [26, 3]:
        combo.clear()
        for i in range(count):
            combo.add_item("Entry %02d" % i)
        combo.select(0)
        combo.show_popup()
        var up = false
        for i in range(10):
            await process_frame
            up = up or popup.visible
            if up and i >= 1: break
        var frame_rect = frame.get_global_rect() if frame != null else Rect2()
        var combo_rect = combo.get_global_rect()
        var rect = Rect2(Vector2(popup.position), Vector2(popup.size))
        report[str(count)] = {"shown": up, "items": popup.item_count, "popup": [rect.position.x, rect.position.y, rect.size.x, rect.size.y],
            "combo": [combo_rect.position.x, combo_rect.position.y, combo_rect.size.x, combo_rect.size.y],
            "frame": [frame_rect.position.x, frame_rect.position.y, frame_rect.size.x, frame_rect.size.y],
            "max": [popup.max_size.x, popup.max_size.y], "embedded": popup.is_embedded()}
        if count == 26:
            for arg in OS.get_cmdline_user_args():
                if arg.begins_with("--popup-shot="):
                    root.get_texture().get_image().save_png(arg.trim_prefix("--popup-shot="))
        popup.hide()
        await process_frame
    print("CAMPAIGN POPUP ", JSON.stringify(report["26"]))
    print("CAMPAIGN POPUP SHORT ", JSON.stringify({"long": report["26"]["popup"][3], "short": report["3"]["popup"][3], "items": report["3"]["items"], "shown": report["3"]["shown"]}))
    quit(0)
''', encoding="utf-8")
        result, _ = front.run_front_end(output, "popup", (
            "--eawr-front-end-test-campaign", "start", "--eawr-attract", "off", "--eawr-audio", "off",
            "--popup-shot=" + str(output / "popup.png"), *extra),
            engine=("--script", str(driver)), scripted=True, with_capture=False)
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        line = re.search(r"CAMPAIGN POPUP (\{.*\})", result.stdout)
        self.assertIsNotNone(line, result.stdout[-6000:])
        data = json.loads(line.group(1))
        short = json.loads(re.search(r"CAMPAIGN POPUP SHORT (\{.*\})", result.stdout).group(1))
        self.assertTrue(short["shown"] and short["items"] == 3, short)
        self.assertEqual(short["short"], short["long"],
                         "a short list must keep the authored box height of the long one: %s" % short)
        self.assertTrue(data["shown"], "the faction popup never opened: %s" % data)
        self.assertEqual(data["items"], 26, data)
        px, py, pw, ph = data["popup"]
        fx, fy, fw, fh = data["frame"]
        self.assertLess(ph, 0.5 * fh, "the faction popup is not bounded by the authored list budget: %s" % data)
        self.assertTrue(fx <= px and fy <= py and px + pw <= fx + fw and py + ph <= fy + fh,
                        "the faction popup spills out of the dialog: %s" % data)

    def test_named_campaign_starts_without_editing_technology(self):
        with tempfile.TemporaryDirectory(prefix="front-end-named-campaign-") as temporary:
            output = pathlib.Path(temporary)
            report = output / "named.json"
            campaign = "Sandbox_Rim_Worlds_Empire"
            result, _ = front.run_front_end(output, "named", (
                "--eawr-front-end-test-campaign", "campaign:" + campaign,
                "--eawr-attract", "off", "--eawr-audio", "off",
                "--eawr-galactic-paused", "yes", "--eawr-report", str(report),
                "--eawr-save-dir", str(output / "saves")))
            self.assertEqual(result.returncode, 0, result.stdout[-6000:])
            started = STARTED.search(result.stdout)
            self.assertIsNotNone(started, result.stdout[-6000:])
            self.assertEqual(started.group(1), campaign)
            self.assertNotIn("EAWR campaign technology options:", result.stdout)
            self.assertNotIn("EAWR campaign unchanged technology edit:", result.stdout)
            data = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(data["campaign"], campaign)
            self.assertEqual(data["failure"], "")

    def test_galactic_conquest_start_plays_only_the_button_press(self):
        # WGP-205: retail's Galactic Conquest Start plays only the button press, no SFXEvent_GUI_Start_Campaign faction
        # cue (owner-footage 2026-11-30 retail-campaign-start-*.mp4). The walk reports what Start asked the menu audio for.
        with tempfile.TemporaryDirectory(prefix="front-end-start-sounds-") as temporary:
            output = pathlib.Path(temporary)
            result, _ = front.run_front_end(output, "startsounds", (
                "--eawr-front-end-test-campaign", "campaign:Sandbox_Rim_Worlds_Empire",
                "--eawr-attract", "off",
                "--eawr-galactic-paused", "yes", "--eawr-report", str(output / "startsounds.json"),
                "--eawr-save-dir", str(output / "saves")))
            self.assertEqual(result.returncode, 0, result.stdout[-6000:])
            self.assertIsNotNone(STARTED.search(result.stdout), result.stdout[-6000:])
            sounds = re.search(r"EAWR front end start sounds: (\d+) last (\S+)", result.stdout)
            self.assertIsNotNone(sounds, result.stdout[-6000:])
            self.assertEqual(sounds.group(1), "1", "Start asks for one sound: the button press")
            self.assertEqual(sounds.group(2), "GUI_Common_Dialog_Button_Press")
            self.assertNotIn("GUI_Select_", result.stdout)

    def test_shared_and_fresh_setup_content_have_identical_campaign_states(self):
        # Same executable, source data, authored campaign and seed. Exercise tick zero and
        # a running AI campaign so a cached catalogue cannot silently change setup or live rules.
        with tempfile.TemporaryDirectory(prefix="front-end-content-identity-") as temporary:
            output = pathlib.Path(temporary)
            for target in (0, 600):
                reports = []
                for fresh in (True, False):
                    label = f"{'fresh' if fresh else 'shared'}-{target}"
                    report = output / f"{label}.json"
                    extra = ("--eawr-front-end-test-campaign", "start", "--eawr-attract", "off",
                             "--eawr-audio", "off", "--eawr-report", str(report),
                             "--eawr-save-dir", str(output / label / "saves"))
                    if fresh:
                        extra += ("--eawr-gc-fresh-content",)
                    if target:
                        # #10249: the story objectives window pauses the galaxy, so close it as it opens.
                        extra += ("--eawr-galactic-all-ai", "yes", "--eawr-galactic-seed", "5198",
                                  "--eawr-galactic-ticks", str(target), "--eawr-galactic-dismiss-story", "yes")
                    else:
                        extra += ("--eawr-galactic-paused", "yes")
                    result, _ = front.run_front_end(output, label, extra)
                    self.assertEqual(result.returncode, 0, result.stdout[-6000:])
                    data = json.loads(report.read_text(encoding="utf-8"))
                    self.assertEqual(data["mode"], "galactic")
                    self.assertEqual(data["failure"], "")
                    self.assertEqual("gc.build_view.reused_catalog" in result.stdout, not fresh)
                    self.assertRegex(data["live_session"]["snapshot_sha256"], r"^[0-9a-f]{64}$")
                    if target:
                        self.assertRegex(data["ai_proof"]["end_state_hash"], r"^[0-9a-f]{64}$")
                    reports.append(data)
                for field in ("campaign", "profile", "layers", "snapshot", "native_ai_players"):
                    self.assertEqual(reports[0][field], reports[1][field], (target, field))
                self.assertEqual(reports[0]["live_session"]["snapshot_sha256"],
                                 reports[1]["live_session"]["snapshot_sha256"], target)
                if target:
                    self.assertEqual(reports[0]["ai_proof"]["end_state_hash"],
                                     reports[1]["ai_proof"]["end_state_hash"], target)

    def test_custom_campaign_starts_the_galactic_mode(self):
        with tempfile.TemporaryDirectory(prefix="front-end-campaign-") as temporary:
            output = pathlib.Path(os.environ.get("EAWR_FRONT_END_EYECHECK", temporary)).resolve() / "campaign"
            output.mkdir(parents=True, exist_ok=True)
            report = output / "start.json"
            result, capture = front.run_front_end(output, "start", (
                "--eawr-front-end-test-campaign", "start", "--eawr-audio", "off", "--eawr-lighting", "sh",
                "--eawr-report", str(report), "--eawr-save-dir", str(pathlib.Path(temporary) / "saves")))
            log = result.stdout
            self.assertEqual(result.returncode, 0, log[-6000:])
            self.assertIn("EAWR front end ready", log)
            opened = SUMMARY.search(log)
            self.assertIsNotNone(opened, log[-6000:])
            self.assertEqual(opened.group(1), "opened")
            # WGP-40/66: campaigns come from the data, nothing is selected on open and Start waits.
            self.assertGreaterEqual(int(opened.group(2)), 1)
            self.assertGreaterEqual(int(opened.group(3)), 1)
            self.assertEqual((opened.group(4), opened.group(6), opened.group(7)), ("none", "normal", "disabled"))
            selected = [match for match in SUMMARY.finditer(log) if match.group(1) == "selected"]
            self.assertEqual(len(selected), 1, log[-6000:])
            self.assertEqual((selected[0].group(4), selected[0].group(6), selected[0].group(7)),
                             ("0", "normal", "enabled"))
            self.assertEqual(selected[0].group(8), "enabled")
            started = STARTED.search(log)
            self.assertIsNotNone(started, log[-6000:])
            self.assertIn("EAWR front end attract stopped: campaign start", log)
            self.assertLess(log.index("EAWR front end attract stopped: campaign start"),
                            log.index("EAWR front end campaign started:"))
            # #8590: the menu's decoded atlas pages (two, ~200 MiB each) are gone before the campaign builds.
            released = RELEASED.search(log)
            self.assertIsNotNone(released, log[-6000:])
            self.assertGreater(int(released.group(1)), 50 * 1024 * 1024, "the UI atlas page copy stayed resident")
            self.assertLess(released.start(), log.index("EAWR front end campaign started:"))
            self.assertEqual(started.group(3), "normal")
            data = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(data["mode"], "galactic")
            self.assertNotEqual(data["status"], "failed", data.get("failure"))
            self.assertEqual(data["failure"], "")
            self.assertEqual(data["campaign"], started.group(1))
            # WGP-73: the staging screen's galaxy preview drew the selected campaign.
            self.assertRegex(log, r"campaign opened: .*; preview none")
            self.assertRegex(log, r"campaign selected: .*; preview \S+")
            self.assertEqual(data["snapshot"]["ownership"], "authored-starting-forces")
            for label in ("single_player", "campaign_setup", "campaign_selected"):
                image = capture.parent / (capture.stem + "." + label + ".png")
                self.assertGreater(image.stat().st_size, 10000, label)


    def test_native_ai_switch_from_the_menu(self):
        # Exercise real menu selection and Start, without the all-AI capture override.
        output = pathlib.Path(tempfile.mkdtemp(prefix="front-end-native-ai-")).resolve()
        for flag, installed in ((None, True), ("off", False), ("on", True)):
            with self.subTest(flag=flag):
                label = flag or "default"
                report = output / (label + ".json")
                extra = ("--eawr-front-end-test-campaign", "start", "--eawr-attract", "off",
                         "--eawr-audio", "off", "--eawr-galactic-paused", "yes",
                         "--eawr-report", str(report), "--eawr-save-dir", str(output / label / "saves"))
                if flag is not None:
                    extra += ("--eawr-galactic-ai", flag)
                result, _ = front.run_front_end(output, label, extra)
                self.assertEqual(result.returncode, 0, result.stdout[-6000:])
                self.assertIsNotNone(STARTED.search(result.stdout), result.stdout[-6000:])
                data = json.loads(report.read_text(encoding="utf-8"))
                self.assertEqual(data["mode"], "galactic")
                self.assertEqual(data["failure"], "")
                self.assertIs(data["live_session"]["native_ai_installed_at_start"], installed)
                self.assertEqual(bool(data["native_ai_players"]), installed)
                self.assertEqual("ai_activity" in data, installed)
                for row in data["native_ai_players"]:
                    self.assertTrue(row["faction"] and row["player_type"])
                if installed:
                    self.assertRegex(result.stdout, r"EAWR galactic: native AI on for [1-9][0-9]* AI players \(.+\)")
                else:
                    self.assertIn("EAWR galactic: native AI off", result.stdout)

    def test_galactic_reveal_switch_from_the_menu(self):
        # #3931: the draw-only fog reveal reaches a campaign started from the menu.
        output = pathlib.Path(tempfile.mkdtemp(prefix="front-end-galactic-reveal-")).resolve()
        for flag, revealed in ((None, False), ("off", False), ("on", True)):
            with self.subTest(flag=flag):
                label = flag or "default"
                report = output / (label + ".json")
                extra = ("--eawr-front-end-test-campaign", "start", "--eawr-attract", "off",
                         "--eawr-audio", "off", "--eawr-galactic-paused", "yes",
                         "--eawr-report", str(report), "--eawr-save-dir", str(output / label / "saves"))
                if flag is not None:
                    extra += ("--eawr-galactic-reveal", flag)
                result, _ = front.run_front_end(output, label, extra)
                self.assertEqual(result.returncode, 0, result.stdout[-6000:])
                self.assertIsNotNone(STARTED.search(result.stdout), result.stdout[-6000:])
                data = json.loads(report.read_text(encoding="utf-8"))
                self.assertEqual(data["mode"], "galactic")
                self.assertEqual(data["failure"], "")
                self.assertIs(data["live_session"]["galactic_reveal"], revealed)


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the viewer GPU lane and installed game data")
class CampaignTechnologyGpu(unittest.TestCase):
    def test_accepted_level_five_for_every_faction_and_another_campaign(self):
        for campaign, internal, card, focus in (
                ("Sandbox_Equal_Footing_Rebel", 4, "R_Galactic_Turbolaser_Tower_Defenses", None),
                ("Sandbox_Equal_Footing_Empire", 5, "E_Galactic_Turbolaser_Tower_Defenses", None),
                ("Sandbox_Equal_Footing_Underworld", 5, "U_Ground_Vehicle_Factory", None),
                ("Sandbox_Rim_Worlds_Empire", 5, "Ground_Empire_Hypervelocity_Gun", 12)):
            with self.subTest(campaign=campaign):
                output = pathlib.Path(tempfile.mkdtemp(prefix="accepted-tech-five-")).resolve()
                report = output / "technology.json"
                extra = ("--eawr-front-end-test-campaign", "tech5:" + campaign,
                    "--eawr-audio", "off", "--eawr-lighting", "sh", "--eawr-environment", "map",
                    "--eawr-shadows", "on", "--eawr-report", str(report))
                if focus is not None:
                    extra += ("--eawr-galactic-focus", str(focus))
                result, capture = front.run_front_end(output, "technology", extra)
                self.assertEqual(result.returncode, 0, result.stdout[-6000:])
                self.assertIn("EAWR campaign technology options: start=5 max=5 custom=1", result.stdout)
                data = json.loads(report.read_text(encoding="utf-8"))
                self.assertEqual(data["failure"], "")
                self.assertEqual(data["campaign"], campaign)
                self.assertEqual(data["technology"], {"player": data["local"]["player"],
                    "current": internal, "maximum": internal, "displayed": 5})
                label = next(row for row in data["command_bar"]["planet_block"] if row["name"] == "Text_Tech_Level")
                self.assertEqual(label["visible"], data["local"]["faction"] != "Underworld")
                if label["visible"]:
                    self.assertEqual(label["text"], "5")
                choice = next(row for row in data["command_bar"]["production_choices"] if row["type"] == card)
                self.assertTrue(choice["enabled"], choice)
                self.assertGreater(capture.stat().st_size, 10000)

    @classmethod
    def run_technology(cls):
        if hasattr(cls, "evidence"):
            return cls.evidence
        output = pathlib.Path(tempfile.mkdtemp(prefix="campaign-technology-")).resolve()
        report = output / "technology.json"
        result, capture = front.run_front_end(output, "technology", (
            "--eawr-front-end-test-campaign", "tech:Sandbox_Rim_Worlds_Empire", "--eawr-galactic-focus", "12",
            "--eawr-audio", "off", "--eawr-lighting", "sh",
            "--eawr-environment", "map", "--eawr-shadows", "on", "--eawr-report", str(report)))
        cls.evidence = result, capture, report
        return cls.evidence

    def test_starting_technology_setup_screen(self):
        result, capture, _ = self.run_technology()
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        self.assertIn("EAWR campaign technology options: start=4 max=5 custom=1", result.stdout)
        self.assertIn("EAWR campaign unchanged technology edit: 1", result.stdout)
        image = capture.parent / (capture.stem + ".campaign_technology.png")
        self.assertGreater(image.stat().st_size, 10000)

    def test_level_four_build_list_in_game(self):
        result, capture, report = self.run_technology()
        self.assertEqual(result.returncode, 0, result.stdout[-6000:])
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["failure"], "")
        self.assertEqual(data["campaign"], "Sandbox_Rim_Worlds_Empire")
        # Stock Rim Worlds planet 12 is Fondor, with the authored heavy factory.
        # The hypervelocity gun requires tech 3 and that structure; startup at 4
        # permits its authored technology while preserving the prerequisite gate.
        choice = next(row for row in data["command_bar"]["production_choices"]
                      if row["type"] == "Ground_Empire_Hypervelocity_Gun")
        self.assertTrue(choice["enabled"], choice)
        self.assertEqual(choice["price"], 3000)
        self.assertGreater(capture.stat().st_size, 10000)


class TutorialPickerContracts(unittest.TestCase):
    def test_walk_goes_through_the_gadget_and_the_picker(self):
        source = (SRC / "front_end_mode.cpp").read_text(encoding="utf-8")
        walk = source.split("std::optional<int> FrontEndMode::State::run_tutorial_test() {", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("IDC_MAIN_MENU_TUTORIAL", walk)
        self.assertIn("S::tutorial_picker", walk)
        self.assertIn("IDC_PLAY_BUTTON", walk)
        self.assertIn('options.campaign_test == "tutorial"', source)


@unittest.skipUnless(RUNTIME and GAME_ROOT, "requires the viewer GPU lane and installed game data")
class TutorialFromMenuGpu(unittest.TestCase):
    def walk(self, extra=()):
        output = pathlib.Path(tempfile.mkdtemp(prefix="front-end-tutorial-"))
        report = output / "tutorial.json"
        result, capture = front.run_front_end(output, "tutorial", (
            "--eawr-front-end-test-campaign", "tutorial", "--eawr-attract", "off", "--eawr-audio", "off",
            "--eawr-galactic-paused", "yes", "--eawr-report", str(report),
            "--eawr-save-dir", str(output / "saves"), *extra))
        print("tutorial walk output:", output)
        return output, report, result

    def check_picker(self, output, result):
        log = result.stdout
        self.assertIn("EAWR front end tutorial picker:", log, log[-6000:])
        self.assertIn("start enabled", log.split("EAWR front end tutorial selected:", 1)[-1].splitlines()[0], log[-6000:])
        self.assertTrue((output / "tutorial.tutorial_picker.png").is_file())

    def check(self, output, report, result):
        log = result.stdout
        self.check_picker(output, result)
        self.assertEqual(result.returncode, 0, log[-6000:])
        self.assertIsNotNone(STARTED.search(log), log[-6000:])
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["failure"], "")

    def test_stock_tutorial_set_reaches_the_start_from_the_gadget(self):
        # The stock tutorial set is refused by the galactic mode (its authored item omissions are not built yet):
        # the gadget, the picker and Start work, and the refusal reaches the player as a notice.
        output, _, result = self.walk()
        self.check_picker(output, result)
        self.assertIn("EAWR front end campaign refused:", result.stdout)

    @unittest.skipUnless(os.environ.get("EAWR_REMAKE_MOD_ROOT"), "needs a mod host (--needs-mod)")
    def test_thrawns_revenge_entry_starts_from_the_gadget(self):
        mod = pathlib.Path(os.environ["EAWR_REMAKE_MOD_ROOT"]).parent / "1125571106"
        if not mod.is_dir():
            self.skipTest("the Thrawn's Revenge workshop item is not on this host")
        self.check(*self.walk(("--eawr-mod-root", str(mod))))


if __name__ == "__main__":
    unittest.main()
