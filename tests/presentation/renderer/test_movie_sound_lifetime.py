"""A full-screen movie's sound must outlive its player: the engine's playback keeps only a plain pointer to its generator."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

GODOT = os.environ.get("EAWR_GODOT_EXECUTABLE")
SCRIPT = Path(__file__).with_name("movie_sound_lifetime.gd")
RUNS = 8


class MovieSoundLifetime(unittest.TestCase):
    def test_the_viewer_ties_the_generator_to_its_playback(self):
        source = (Path(__file__).parents[3] / "apps/viewer/src/full_screen_movie.cpp").read_text(encoding="utf-8")
        movie_sound = source[source.index("class MovieSound final"):]
        taken = movie_sound.index("playback_ = player_->get_stream_playback();")
        self.assertIn('playback_->set_meta("generator", generator_);', movie_sound[taken:movie_sound.index("feed_->start(playback_);", taken)])

    @unittest.skipUnless(GODOT, "requires the engine (EAWR_GODOT_EXECUTABLE)")
    def test_a_playback_that_holds_its_generator_never_freezes_the_sound(self):
        # Measured 2026-12-14 with the pinned engine, 40 runs each: 27 froze with the argument `free`, none with `keep`.
        with tempfile.TemporaryDirectory(prefix="eawr-movie-sound-") as folder:
            (Path(folder) / "project.godot").write_text('config_version=5\n[application]\nconfig/name="sound"\n', encoding="utf-8")
            runs = [subprocess.Popen([GODOT, "--headless", "--audio-driver", "Dummy", "--path", folder, "--script", str(SCRIPT), "--", "keep"],
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) for _ in range(RUNS)]
            frozen = 0
            for run in runs:
                try:
                    output, _ = run.communicate(timeout=240)
                    self.assertIn("rounds done", output)
                except subprocess.TimeoutExpired:
                    run.kill()
                    run.communicate()
                    frozen += 1
        self.assertEqual(frozen, 0, "the sound thread froze")


if __name__ == "__main__":
    unittest.main()
