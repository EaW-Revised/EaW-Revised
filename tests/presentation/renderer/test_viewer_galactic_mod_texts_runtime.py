"""#11288 and #11290 in the campaign they were reported from (Awakening of the Rebellion, the Underworld's full campaign).

* The mission page whose event a script fills (Add_Dialog_Text) plays in steps and ends with the script's lines (WST-137).
* The planet that carries the gambling ability itself lists its winnings under its own name (WGEP-178).
* The intro goal stands above the tech goal, as in the original (#11397).

And #11396 in Thrawn's Revenge: the opening mission page starts the sound its chapter names (WST-137).
#11431: it shows the speaker's hologram, which moves while the page pauses the game and goes when the page closes. A page's
speech (an authored page and voice file over the stock campaign) plays through that pause too and ends the hologram.

Pictures: EAWR_MOD_TEXTS_PICTURES_DIR keeps the root viewport of each step.
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest
import wave

from tests.presentation.renderer import test_viewer_galactic_command_bar_runtime as support

AOTR_ID = "1397421866"
TR_ID = "1125571106"
CAMPAIGN = "Awakening_of_the_Rebellion_Big_Campaign_Underworld"
GAMBLING_PLANET = "OrdMantell_Big"
# The campaign plays its intro movies first; the page that follows pauses the game until it is closed.
CLOSE_INTRO_PAGE = [["page"], ["wait", 2.0], ["escape"]]
PAGE_TAG = "Crime_Story_Dialog"

DRIVER = '''extends SceneTree
var steps = %(steps)s
var shots = %(shots)s
var index = 0
var next_at = 0.0
var elapsed = 0.0
func _initialize():
    var instance = load(ProjectSettings.get_setting("application/run/main_scene")).instantiate()
    root.add_child(instance)
    current_scene = instance
func finish(code):
    current_scene.propagate_notification(Node.NOTIFICATION_WM_CLOSE_REQUEST)
    quit(code)
func press(position):
    move(position)
    for down in [true, false]:
        var event = InputEventMouseButton.new()
        event.button_index = MOUSE_BUTTON_LEFT
        event.pressed = down
        event.position = position
        event.global_position = position
        Input.parse_input_event(event)
func move(position):
    var motion = InputEventMouseMotion.new()
    motion.position = position
    motion.global_position = position
    Input.parse_input_event(motion)
func escape():
    for pressed in [true, false]:
        var key = InputEventKey.new()
        key.keycode = KEY_ESCAPE
        key.physical_keycode = KEY_ESCAPE
        key.pressed = pressed
        Input.parse_input_event(key)
# The control of this name that is on the screen; a hidden dialog can hold one of the same name.
func shown(name):
    for node in root.find_children(name, "Control", true, false):
        if node.is_visible_in_tree(): return node
    return null
# The command bar's movie, the voice that plays and the rows of the page's lists, as they are now.
var notes = {}
func movie_node():
    for node in root.find_children("*", "TextureRect", true, false):
        if node.has_meta("eawr_movie_selected_frame") and node.name != "EAWR_HUD_MOVIE_WARMUP" and node.is_visible_in_tree(): return node
    return null
func note(label):
    var movie = movie_node()
    var seen = {"movie": null, "voices": [], "rows": []}
    if movie != null:
        var rect = movie.get_global_rect()
        seen["movie"] = {"name": String(movie.name), "frame": movie.get_meta("eawr_movie_selected_frame"),
            "rect": [rect.position.x, rect.position.y, rect.size.x, rect.size.y]}
    for voice in root.find_children("*", "AudioStreamPlayer", true, false):
        if voice.is_playing() and not voice.stream_paused and voice.get_bus() == "EAWR_Voice": seen["voices"].append(voice.get_stream().get_length())
    var summary = root.find_child("galactic_story_summary", true, false)
    if summary != null and summary.is_visible_in_tree():
        for list in summary.find_children("*", "ItemList", true, false): seen["rows"].append(list.get_item_count())
    notes[label] = seen
    var file = FileAccess.open(shots + "/notes.json", FileAccess.WRITE)
    file.store_string(JSON.stringify(notes))
    file.close()
# The row of the summary's goal list that starts with the page's name.
func goal_row(text):
    var summary = root.find_child("galactic_story_summary", true, false)
    if summary == null: return null
    for list in summary.find_children("*", "ItemList", true, false):
        for item in list.get_item_count():
            if list.get_item_text(item) == text:
                return list.get_global_transform() * list.get_item_rect(item).get_center()
    return null
func _process(delta):
    elapsed += delta
    if elapsed > 400.0:
        finish(2)
        return false
    if elapsed < next_at: return false
    if index >= steps.size():
        finish(0)
        return false
    var step = steps[index]
    if step[0] == "wait": next_at = elapsed + step[1]
    elif step[0] == "escape": escape()
    elif step[0] == "press" or step[0] == "hover":
        var target = shown(step[1])
        if target == null: return false
        if step[0] == "press": press(target.get_global_rect().get_center())
        else: move(target.get_global_rect().get_center())
    elif step[0] == "page": # until the summary window is up
        var summary = root.find_child("galactic_story_summary", true, false)
        if summary == null or not summary.is_visible_in_tree(): return false
    elif step[0] == "movie": # until the hologram is up
        if movie_node() == null: return false
    elif step[0] == "note": note(step[1])
    elif step[0] == "goal":
        var at = goal_row(step[1])
        if at == null: return false
        press(at)
    elif step[0] == "shot": root.get_viewport().get_texture().get_image().save_png(shots + "/" + step[1] + ".png")
    index += 1
    return false
'''


def mod_root(workshop_id):
    override = os.environ.get("EAWR_MOD_ROOT_" + workshop_id)
    remake = os.environ.get("EAWR_REMAKE_MOD_ROOT")
    root = override or (str(pathlib.Path(remake).parent / workshop_id) if remake else "")
    return root if root and (pathlib.Path(root) / "Data").is_dir() else None


class ModCampaign:
    MOD_ID, CAMPAIGN = AOTR_ID, CAMPAIGN

    def mod_layer(self):
        return mod_root(self.MOD_ID)

    def play(self, name, steps, *extra):
        keep = os.environ.get("EAWR_MOD_TEXTS_PICTURES_DIR")
        directory = (pathlib.Path(keep) if keep else pathlib.Path(tempfile.mkdtemp(prefix="eawr-mod-texts-"))) / name
        directory.mkdir(parents=True, exist_ok=True)
        fonts = directory / "fonts"
        subprocess.run([sys.executable, str(support.ROOT / "tools/fonts/extract_eaw_fonts.py"), "--game-root", support.GAME_ROOT,
                        "--out", str(fonts), "--allow-unknown-build", "--json"], capture_output=True, text=True, timeout=120, check=True)
        layer = directory / "revised" / "Data" / "XML"
        layer.mkdir(parents=True, exist_ok=True)
        (layer / "RevisedIncomeBreakdown.xml").write_bytes(
            (support.ROOT / "tools/revised_income_breakdown/RevisedIncomeBreakdown.xml").read_bytes())
        settings = directory / "settings.cfg"
        settings.write_text("eawr-settings 1\nrevised_layer_enabled=1\nrevised_layer_path=%s\n" % (directory / "revised").as_posix(),
                            encoding="utf-8")
        report, driver = directory / "report.json", directory / "driver.gd"
        driver.write_text(DRIVER % {"steps": json.dumps(steps), "shots": json.dumps(directory.as_posix())}, encoding="utf-8")
        result = subprocess.run([
            os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1600x900", "--path", str(support.ROOT / "apps/viewer/project"),
            "--script", str(driver), "--", "--eawr-galactic", self.CAMPAIGN, "--eawr-game-root", support.GAME_ROOT,
            "--eawr-mod-root", self.mod_layer(), "--eawr-font-cache", str(fonts), "--eawr-galactic-paused", "no",
            "--eawr-settings-file", str(settings), "--eawr-report", str(report), *extra],
            cwd=support.ROOT, capture_output=True, text=True, timeout=600, check=False, env={**os.environ, "EAWR_BINK_TRACE": "1"})
        (directory / "viewer.log").write_text(result.stdout + result.stderr, encoding="utf-8")
        self.assertEqual(result.returncode, 0, (result.stdout + result.stderr)[-4000:])
        notes = directory / "notes.json"
        self.notes = json.loads(notes.read_text(encoding="utf-8")) if notes.is_file() else {}
        return json.loads(report.read_text(encoding="utf-8"))


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and mod_root(TR_ID),
                     "requires GPU viewer, installed FoC and Thrawn's Revenge")
class GalacticModPageSoundRuntime(ModCampaign, unittest.TestCase):
    MOD_ID, CAMPAIGN = TR_ID, "Orinda_Empire"

    def test_the_opening_mission_page_starts_its_sound_once(self):
        data = self.play("page-sound", [["page"], ["wait", 3.0], ["shot", "page"]])
        summary, audio = data["story_summary"], data["galactic_audio"]
        self.assertTrue(summary["visible"], "the campaign opens its mission page")
        rows = next(row for row in summary["controls"] if row["name"] == "IDC_STORY_RECAP")["items"]
        self.assertTrue(rows, "the page shows its text")
        starts = [row for row in audio["sample_starts"] if row["event"].casefold() == "button_press"]
        self.assertEqual([row["kind"] for row in starts], ["pooled_2d"], audio["sounds"])
        self.assertAlmostEqual(starts[0]["gain"], 0.55, places=2, msg="the event's authored volume")

    def test_the_speakers_hologram_moves_while_the_page_is_open_and_goes_with_it(self):
        data = self.play("page-hologram", [["page"], ["movie"], ["wait", 4.0], ["note", "open"], ["shot", "1-open"], ["wait", 0.7],
                                           ["note", "later"], ["escape"], ["wait", 1.0], ["note", "closed"], ["shot", "2-closed"]])
        opened, later = self.notes["open"]["movie"], self.notes["later"]["movie"]
        self.assertEqual((opened["name"], later["name"]), ("Pellaeon_Loop", "Pellaeon_Loop"))
        self.assertNotEqual(opened["frame"], later["frame"], "the page's own pause does not hold the hologram")
        x, y, width, height = opened["rect"]
        window = next(row for row in data["story_summary"]["controls"] if row["name"] == "IDC_STORY_RECAP")["rect"]
        self.assertTrue(x >= 0 and y >= 0 and x + width <= window[0], "beside the window: %s, %s" % (opened, window))
        self.assertFalse(data["story_summary"]["visible"])
        self.assertIsNone(self.notes["closed"]["movie"], "closing the page ends it")


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticPageSpeechRuntime(ModCampaign, unittest.TestCase):
    CAMPAIGN = "Sandbox_Equal_Footing_Underworld"

    def setUp(self):
        self.layer = pathlib.Path(tempfile.mkdtemp(prefix="eawr-page-speech-"))

    def mod_layer(self):
        return str(self.layer)

    def author(self, seconds):
        """The stock intro page with a hologram, a speech of this length and one line of text on each side of its end."""
        data = self.layer / "Data"
        for folder in ("XML", "Scripts/Story", "Audio/Speech/English"):
            (data / folder).mkdir(parents=True, exist_ok=True)
        (data / "XML/SpeechEvents.xml").write_text('<SpeechEvents><SpeechEvent Name="EAWR_PAGE_SPEECH"><Files>page.wav</Files>'
                                                   '<Volume_Percent>10</Volume_Percent></SpeechEvent></SpeechEvents>', encoding="utf-8")
        with wave.open(str(data / "Audio/Speech/English/page.wav"), "wb") as stream:
            stream.setnchannels(1)
            stream.setsampwidth(2)
            stream.setframerate(8000)
            stream.writeframes(b"\x80\x00" * (8000 * seconds))
        page = ("TITLE TEXT_STORY_TRANSMISSION_TYBER\nMOVIE Tyber_Loop\nDIALOG EAWR_PAGE_SPEECH\nTEXT TEXT_CAMPAIGN_SINGLE_10A\n"
                "WAIT_SPEECH\nTEXT TEXT_CAMPAIGN_SINGLE_10B\n")
        (data / "Scripts/Story/Dialog_Expansion_GC_Solo.txt").write_text(
            "\n".join("[CHAPTER %d]\n%s" % (chapter, page) for chapter in range(24)), encoding="utf-8")

    def test_a_page_waits_for_its_speech_and_the_end_of_it_ends_the_hologram(self):
        self.author(6)
        data = self.play("page-speech", [["page"], ["movie"], ["wait", 1.0], ["note", "speaking"], ["wait", 8.0], ["note", "over"]])
        self.assertTrue(data["story_summary"]["visible"])
        speaking, over = self.notes["speaking"], self.notes["over"]
        self.assertEqual(speaking["movie"]["name"], "Tyber_Loop")
        self.assertEqual(speaking["voices"], [6.0], "the page's own pause does not hold the speech")
        self.assertEqual((over["movie"], over["voices"]), (None, []))
        self.assertTrue(0 < speaking["rows"][0] < over["rows"][0], "WAIT_SPEECH holds the second line: %s, %s" % (speaking, over))
        self.assertFalse(data["story_summary"]["speaking"])

    def test_closing_the_page_stops_its_speech(self):
        self.author(60)
        data = self.play("page-speech-closed", [["page"], ["movie"], ["wait", 1.0], ["note", "speaking"], ["escape"], ["wait", 1.0], ["note", "closed"]])
        self.assertFalse(data["story_summary"]["visible"])
        self.assertEqual(self.notes["speaking"]["voices"], [60.0])
        self.assertEqual((self.notes["closed"]["movie"], self.notes["closed"]["voices"]), (None, []))


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT, "requires GPU viewer and installed FoC")
class GalacticStoryPauseSpeechRuntime(ModCampaign, unittest.TestCase):
    """#10705, WST-109: a plot pauses the galaxy, speaks with the speaker's hologram and waits for its line."""
    CAMPAIGN = "Sandbox_Gateways_Rebel"
    PLOT = "Story_Sandbox_27_Rebel.XML"  # the campaign's one story plot, which this test replaces
    SECONDS = 60

    def setUp(self):
        self.layer = pathlib.Path(tempfile.mkdtemp(prefix="eawr-story-pause-speech-"))
        data = self.layer / "Data"
        for folder in ("XML", "Audio/Speech/English"):
            (data / folder).mkdir(parents=True, exist_ok=True)
        (data / "XML/SpeechEvents.xml").write_text('<SpeechEvents><SpeechEvent Name="EAWR_PAUSED_SPEECH"><Files>paused.wav</Files>'
                                                   '<Volume_Percent>10</Volume_Percent></SpeechEvent></SpeechEvents>', encoding="utf-8")
        with wave.open(str(data / "Audio/Speech/English/paused.wav"), "wb") as stream:
            stream.setnchannels(1)
            stream.setsampwidth(2)
            stream.setframerate(8000)
            stream.writeframes(b"\x80\x00" * (8000 * self.SECONDS))
        (data / "XML" / self.PLOT).write_text(
            '<?xml version="1.0"?>\n<Story>\n'
            '<Event Name="Hold"><Event_Type>STORY_ELAPSED</Event_Type><Event_Param1>0</Event_Param1>'
            '<Reward_Type>PAUSE_GALACTIC</Reward_Type></Event>\n'
            '<Event Name="Speak"><Event_Type>STORY_TRIGGER</Event_Type><Reward_Type>MULTIMEDIA</Reward_Type>'
            '<Reward_Param8>EAWR_PAUSED_SPEECH</Reward_Param8><Reward_Param9>Tyber_Loop</Reward_Param9>'
            '<Reward_Param10>1</Reward_Param10><Prereq>Hold</Prereq></Event>\n'
            '<Event Name="Go"><Event_Type>STORY_SPEECH_DONE</Event_Type><Event_Param1>EAWR_PAUSED_SPEECH</Event_Param1>'
            '<Reward_Type>UNPAUSE_GALACTIC</Reward_Type></Event>\n</Story>\n', encoding="utf-8")

    def mod_layer(self):
        return str(self.layer)

    def test_voice_and_hologram_go_on_under_a_storys_pause_and_stop_in_the_options(self):
        data = self.play("story-pause-speech", [
            ["movie"], ["wait", 1.5], ["note", "speaking"], ["wait", 0.7], ["note", "later"], ["shot", "1-story-pause"],
            ["escape"], ["press", "IDC_INGAME_OPTIONS"], ["wait", 1.5], ["note", "options"], ["wait", 1.0], ["note", "options-later"],
            ["shot", "2-options"], ["press", "IDC_OK_IN_GAME"], ["wait", 1.0], ["press", "IDC_GAME_OPTIONS_RESUME"], ["wait", 1.5],
            ["note", "resumed"], ["wait", 0.7], ["note", "resumed-later"]], "--eawr-galactic-ai", "off")
        frame = {label: note["movie"]["frame"] for label, note in self.notes.items()}
        voices = {label: note["voices"] for label, note in self.notes.items()}
        self.assertEqual({note["movie"]["name"] for note in self.notes.values()}, {"Tyber_Loop"})
        speech = [float(self.SECONDS)]
        self.assertEqual((voices["speaking"], voices["later"]), (speech, speech), "the story's pause does not hold the voice")
        self.assertNotEqual(frame["speaking"], frame["later"], "nor the hologram, long before the line ends")
        self.assertEqual((voices["options"], voices["options-later"]), ([], []), "the options hold the voice")
        self.assertEqual(frame["options"], frame["options-later"], "and the hologram")
        self.assertEqual((voices["resumed"], voices["resumed-later"]), (speech, speech), "both go on after them")
        self.assertNotEqual(frame["resumed"], frame["resumed-later"])
        # The galaxy stood still from the story's pause to the end of the run; the line has not ended yet.
        session = data["live_session"]
        self.assertEqual([step["pause_depth"] for step in session["paused_steps"]], [1, 2, 1], session["paused_steps"])
        self.assertEqual({step["galactic_frame"] for step in session["paused_steps"]}, {session["galactic_frame"]}, session["paused_steps"])
        self.assertEqual(session["pause_depth"], 1)
        movie = data["story_summary"]["movie"]
        self.assertTrue(movie["playing"] and movie["frame"] > 0, movie)


@unittest.skipUnless(support.RUNTIME and support.GAME_ROOT and mod_root(AOTR_ID),
                     "requires GPU viewer, installed FoC and Awakening of the Rebellion")
class GalacticModTextsRuntime(ModCampaign, unittest.TestCase):
    def test_a_scripted_mission_page_plays_in_steps_and_shows_the_scripts_lines(self):
        # The script writes its page 100 game seconds into the campaign.
        data = self.play("mission-page", [*CLOSE_INTRO_PAGE, ["wait", 115.0], ["press", "b_story_arc_g"], ["wait", 2.0],
                                          ["goal", "Crime"], ["wait", 0.25], ["shot", "1-before-the-first-wait"], ["wait", 0.75],
                                          ["shot", "2-authored-text"], ["wait", 2.0], ["shot", "3-script-lines"]])
        summary = data["story_summary"]
        self.assertEqual(summary["selected"], PAGE_TAG, summary["goals"])
        # #11397: the tech goal comes from a script behind the second intro movie, the intro goal after the third; newest first.
        tags = [goal["tag"] for goal in summary["goals"]]
        self.assertLess(tags.index("Intro_Tag"), tags.index("Space_Tech_Tag"), tags)
        controls = {row["name"]: row for row in summary["controls"]}
        rows = [row["text"].strip() for row in controls["IDC_STORY_RECAP"]["items"]]
        script = rows[-4:]
        self.assertTrue(all(script) and rows[-6:-4] == ["", ""], "four lines below two blank rows: %s" % rows)
        self.assertTrue(script[0].endswith("0") and script[1].endswith("0") and "30" in script[2], script)
        self.assertFalse(any("%" in row or "TEXT_" in row for row in script), script)
        self.assertIn(":    ", script[0], "the spaces that line up the values are kept")
        self.assertTrue(summary["header"], "WST-137: a page without a title keeps the header of the page before it")
        page = next(row for row in controls["IDC_GOAL_LIST"]["items"] if row["selected"])
        self.assertEqual(page["colour"], page["colour_bottom"], "WST-138: unread when the list was filled")
        read = [row for row in controls["IDC_GOAL_LIST"]["items"] if row["colour"] != row["colour_bottom"]]
        self.assertTrue(read and all(row["colour_bottom"] == [172, 172, 255, 255] for row in read), "the intro page was read")

    def test_the_mission_log_gives_back_the_pause_state_it_found(self):
        """WST-96, HCB-73: the log stops the galaxy without the pause banner, and closing it neither resumes a game the
        player paused nor leaves a running one stopped."""
        log, close = ["press", "b_story_arc_g"], ["press", "IDC_SUMMARY_DIALOG_CLOSE_BUTTON"]
        start = [*CLOSE_INTRO_PAGE, ["wait", 20.0]]
        cases = {
            "log-running-open": ([log, ["page"], ["wait", 3.0]], 1, False, True),
            "log-running-closed": ([log, ["page"], ["wait", 3.0], close, ["wait", 3.0]], 0, False, False),
            "log-paused-open": ([["press", "b_play_pause"], ["wait", 3.0], log, ["page"], ["wait", 3.0]], 2, True, True),
            "log-paused-closed": ([["press", "b_play_pause"], ["wait", 3.0], log, ["page"], ["wait", 3.0], close, ["wait", 3.0]], 1, True, False),
        }
        for name, (steps, depth, shown, visible) in cases.items():
            with self.subTest(name):
                data = self.play(name, [*start, *steps, ["shot", "end"]])
                button = next(row for row in data["command_bar"]["controls"] if row["name"] == "b_play_pause")
                self.assertEqual((data["story_summary"]["visible"], data["live_session"]["pause_depth"]), (visible, depth))
                self.assertEqual((button["pressed"], data["pause_banner"]["paused_banner"] is not None), (shown, shown))

    def test_a_gambling_planet_lists_its_winnings_under_its_own_name(self):
        lookup = self.play("planet-lookup", [["wait", 20.0]])
        planet = next(row for row in lookup["planets"] if row["name"].casefold() == GAMBLING_PLANET.casefold())
        data = self.play("gambling-planet", [*CLOSE_INTRO_PAGE, ["wait", 45.0], ["hover", "Text_Planetary_Income"], ["wait", 4.0],
                                             ["shot", "income"]], "--eawr-galactic-focus", str(planet["id"]))
        panel = data["command_bar"]["hover_panel"]
        self.assertIsNotNone(panel, "the income panel is up")
        labels = [row[0] for row in panel["rows"]]
        self.assertFalse([label for label in labels if "#" in label or "gambling" in label.casefold()], labels)
        # WGEP-179, the original's order: a start building, base income and trade, then the hero the story brings after the
        # intro films, then the first winnings.
        order = ["Taxes:", "Base Income:", "Trade Routes:", "Illegal Activities:", "Ord Mantell:"]
        self.assertEqual([label for label in labels if label in order], order, labels)


if __name__ == "__main__":
    unittest.main(verbosity=2)
