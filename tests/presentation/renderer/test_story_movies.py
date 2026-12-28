"""WST-73: a story's START_MOVIE movies play over the galaxy in order, and the story goes on after them; TCR-01 to TCR-08: the
3D text crawl of a movie is drawn over it (a real window)."""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
DRIVER = Path(__file__).with_name("story_movies.gd")
# A stock campaign whose one story plot this test replaces.
CAMPAIGN = "Sandbox_Gateways_Rebel"
PLOT = "Story_Sandbox_27_Rebel.XML"


def event(name, kind, reward, parameter="", prereq=""):
    return (f'<Event Name="{name}"><Event_Type>{kind}</Event_Type><Reward_Type>{reward}</Reward_Type>'
            + (f"<Reward_Param1>{parameter}</Reward_Param1>" if parameter else "")
            + (f"<Prereq>{prereq}</Prereq>" if prereq else "") + "</Event>\n")


def movie_plot():
    """Two stock movies, a name the movie table does not hold, then the pause ends."""
    return ('<?xml version="1.0"?>\n<Story>\n' + event("Hold", "STORY_ELAPSED", "PAUSE_GALACTIC")
            + event("First", "STORY_ELAPSED", "START_MOVIE", "Logo1")
            + event("Second", "STORY_MOVIE_DONE", "START_MOVIE", "Logo2", "First")
            + event("Third", "STORY_MOVIE_DONE", "START_MOVIE", "EAWR_No_Such_Movie", "Second")
            + event("Go", "STORY_MOVIE_DONE", "UNPAUSE_GALACTIC", prereq="Third") + "</Story>\n")


def crawl_plot():
    """The stock movie that is black but for its text, and one whose text starts at picture 250 (8.3 s)."""
    return ('<?xml version="1.0"?>\n<Story>\n' + event("Hold", "STORY_ELAPSED", "PAUSE_GALACTIC")
            + event("First", "STORY_ELAPSED", "START_MOVIE", "Star_Wars_Intro")
            + event("Second", "STORY_MOVIE_DONE", "START_MOVIE", "Star_Wars_Intro_Underworld", "First")
            + event("Go", "STORY_MOVIE_DONE", "UNPAUSE_GALACTIC", prereq="Second") + "</Story>\n")


def inked(path, wanted):
    """Where a picture has the colour of a crawl's letters: the box in shares of the window, the pixels and their brightest."""
    from PIL import Image
    with Image.open(path) as source:
        picture = source.convert("RGB")
    width, height = picture.size
    found = [(index % width, index // width, max(pixel)) for index, pixel in enumerate(picture.getdata()) if wanted(*pixel)]
    if not found:
        return {"pixels": 0}
    columns, rows = [at[0] for at in found], [at[1] for at in found]
    return {"pixels": len(found), "brightest": max(at[2] for at in found), "rows": rows, "columns": columns,
            "box": (min(columns) / width, min(rows) / height, max(columns) / width, max(rows) / height)}


def blue(red, green, blue_part):
    return blue_part > 24 and blue_part > green > red and red < 40


def gold(red, green, blue_part):
    return red > 100 and green > 75 and blue_part < red * 0.45 and red >= green

@unittest.skipUnless(os.environ.get("EAWR_GODOT_VIEWER_RUNTIME_TEST") and os.environ.get("EAWR_EAW_GAME_ROOT"),
                     "requires the viewer GPU lane and installed game data")
class StoryMoviesGpu(unittest.TestCase):
    def play(self, plot, *arguments):
        output = Path(tempfile.mkdtemp(prefix="story-movies-"))
        xml = output / "mod" / "Data" / "XML"
        xml.mkdir(parents=True)
        (xml / PLOT).write_text(plot, encoding="utf-8")
        result = subprocess.run(
            [os.environ["EAWR_GODOT_EXECUTABLE"], "--resolution", "1280x720", "--path", str(ROOT / "apps/viewer/project"),
             "--script", str(DRIVER), "--", "--eawr-galactic", CAMPAIGN, "--eawr-mod-root", str(output / "mod"),
             "--eawr-galactic-ai", "off", "--eawr-game-root", os.environ["EAWR_EAW_GAME_ROOT"],
             "--eawr-report", str(output / "report.json"), "--movies-out=" + str(output), *arguments],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", timeout=600)
        (output / "viewer.log").write_text(result.stdout, encoding="utf-8")
        return output, result

    def test_a_movie_shows_its_text_crawl(self):
        output, result = self.play(crawl_plot(), "--movies-shots=1.2,4,6,14,30", "--movies-skip=1", "--movies-skip-after=32")
        print("\n".join(line for line in result.stdout.splitlines() if line.startswith("EAWR story movie")))
        print("pictures in", output)
        self.assertEqual(result.returncode, 0, result.stdout[-4000:])
        self.assertNotIn("without its text crawl", result.stdout)
        # The movie of the first text is black. The text fades in over 80 pictures and then stands still in the middle.
        early, standing = inked(output / "movie-0-1.2.png", blue), inked(output / "movie-0-4.png", blue)
        print({key: value for key, value in early.items() if key not in ("rows", "columns")},
              {key: value for key, value in standing.items() if key not in ("rows", "columns")})
        self.assertGreater(standing["pixels"], 2000)
        left, top, right, bottom = standing["box"]
        self.assertAlmostEqual((left + right) / 2, 0.5, delta=0.02)
        self.assertGreater(right - left, 0.3)
        self.assertGreater(top, 0.3)
        self.assertLess(bottom, 0.7)
        # The original's letters are the 57 pixel size of a 66 pixel line: its second line ends at 0.3617 of the movie, which is
        # 3/4 of this window wide.
        ends = max(column for column, row in zip(standing["columns"], standing["rows"]) if row > 360) / 1280
        self.assertAlmostEqual(ends, 0.125 + 0.75 * 0.3617, delta=0.003)
        # Twice the letters' authored light on white ink, stored as it is: (8, 118, 174). At 1.2 s about half of it shows.
        self.assertAlmostEqual(standing["brightest"], 174, delta=8)
        self.assertGreater(early["brightest"], 174 * 0.25)
        self.assertLess(early["brightest"], 174 * 0.75)
        # The second text comes 250 pictures into its movie and runs away from the viewer: narrower at the top.
        before, running = inked(output / "movie-1-6.png", gold), inked(output / "movie-1-30.png", gold)
        print(before["pixels"], {key: value for key, value in running.items() if key not in ("rows", "columns")})
        self.assertGreater(running["pixels"], 2000)
        self.assertLess(before["pixels"], running["pixels"] / 20)
        self.assertAlmostEqual(running["brightest"], 232, delta=10)
        rows = sorted(running["rows"])
        upper, lower = rows[len(rows) // 10], rows[len(rows) * 9 // 10]

        def spread(first, last):
            columns = [column for column, row in zip(running["columns"], running["rows"]) if first <= row <= last]
            return max(columns) - min(columns)
        self.assertLess(spread(rows[0], upper), spread(lower, rows[-1]) * 0.85)

    def test_the_movies_play_in_order_and_the_game_goes_on(self):
        output, result = self.play(movie_plot(), "--movies-skip=1")
        lines = [line for line in result.stdout.splitlines() if line.startswith("EAWR story movie")]
        print("\n".join(lines))
        info = json.loads((output / "movies.json").read_text(encoding="utf-8"))
        print(info)
        self.assertEqual(result.returncode, 0, result.stdout[-4000:])
        self.assertTrue(info["layer_gone"], info)
        # The story's order, the unknown name last: it is over at once and holds nothing.
        self.assertEqual([re.match(r"EAWR story movie(?: first picture)?: (?:(Logo\d)|.*(EAWR_No_Such_Movie))", line).group(1, 2)
                          for line in lines if "first picture" in line or "EAWR_No_Such_Movie" in line],
                         [("Logo1", None), ("Logo2", None), (None, "EAWR_No_Such_Movie")], lines)
        first, second = info["movies"]
        # Logo1 is 7.5 s long and plays to its end with its sound; Escape ends Logo2 (9.1 s) at 1.5 s.
        self.assertGreater(second["start_ms"] - first["start_ms"], 7000, info)
        self.assertLess(info["ended_ms"] - second["start_ms"], 4000, info)
        self.assertGreater(first["peak_db"], -40, info)
        sound = {line.split(": ", 1)[1].split()[0]: line for line in lines if line.startswith("EAWR story movie audio: ")}
        self.assertIn("complete=true", sound["Logo1"])
        self.assertIn("complete=false", sound["Logo2"])
        # The picture keeps its proportions in the middle of the window.
        width, height = info["window"]
        for row in (first, second):
            scale = min(width / row["movie"][0], height / row["movie"][1])
            for actual, wanted in zip(row["rect"][2:], (row["movie"][0] * scale, row["movie"][1] * scale)):
                self.assertAlmostEqual(actual, wanted, delta=1, msg=str(row))
        self.assertTrue((output / "after.png").is_file())


if __name__ == "__main__":
    unittest.main()
