"""Where a start prepares a mod's shaders, and what it must leave alone (docs/behaviour/shader-activation.md, SAC-18..21)."""

import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]


def read(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")



class ShaderFirstRunTest(unittest.TestCase):
    def test_every_other_start_goes_straight_to_the_load(self):
        setup = read("apps/viewer/src/skirmish_setup_mode.cpp")
        start = setup.index("bool SkirmishSetupMode::preparing_shaders()")
        body = setup[start:setup.index("\n}\n", start)]
        refuse = body.index("requested_shader_policy() != scene::TranslationPolicy::gaps) return false;")
        # The refusal comes before anything is made, so `off` and `all` cost no object, no folder and no frame.
        self.assertLess(refuse, body.index("make_shared"))
        self.assertLess(refuse, body.index("make_unique"))
        process = read("apps/viewer/src/viewer_host_process.cpp")
        frame = process[process.index("if (startup_splash_pending_) {"):]
        self.assertLess(frame.index("preparing_shaders()) return;"), frame.index("startup_splash_pending_ = false;"))
        self.assertLess(frame.index("startup_splash_pending_ = false;"), frame.index("ready_battle_setup();"))

    def test_each_mod_setup_looks_for_the_package_again(self):
        # SAC-41: a package that was missing at first and put back works in the same run, so the answer is not kept.
        owner = read("apps/viewer/src/shader_activation_owner.cpp")
        start = owner.index("scene::TranslationPolicy requested_shader_policy() {")
        body = owner[start:owner.index("\n}\n", start)]
        self.assertIn('is_regular_file(translator_files().package / "manifest.json"', body)
        self.assertNotIn("static ", body)

    def test_escape_skips_only_with_the_button_in_focus(self):
        view = read("apps/viewer/src/shader_first_run_view.cpp")
        self.assertIn("&& skip_->has_focus();", view)
        self.assertNotIn("grab_focus", view)

    def test_an_extra_window_uses_the_folder_the_launcher_names(self):
        # SAC-16: the result lies in the one folder; no other line of the owner picks a folder for it.
        owner = read("apps/viewer/src/shader_activation_owner.cpp")
        self.assertIn('shader_store_root() / "shader-cache"', owner)
        self.assertEqual(owner.count("get_user_data_dir()"), 1)
        # The same switch on both sides, passed for an extra window only.
        self.assertIn('== "--eawr-shader-store"', owner)
        self.assertIn('L"--eawr-shader-store", path_argument(*inputs.shader_store)', read("apps/launcher/src/launch_plan.cpp"))
        flow = read("apps/launcher/src/launcher_flow.cpp")
        extra = flow[flow.index("    if (multi) {\n        // Saves"):]
        self.assertIn("inputs.shader_store = primary_viewer;", extra[:extra.index("\n    }\n")])
        self.assertEqual(flow.count("inputs.shader_store"), 1)

    def test_no_part_of_the_game_hands_source_to_the_translator(self):
        # SAC-22: neither the game nor the helper calls what reads an effect's source, or loads the libraries into the game.
        words = ("source_freezer", "freeze_source", "compile_source", "preprocess_source", "shader_source::", "runtime.open(", "shader-source-effects")
        for path in (ROOT / "apps").rglob("*"):
            if path.suffix in (".cpp", ".hpp", ".py", ".gd", ".json", ".cmake") and "tests" not in path.parts:
                text = path.read_text(encoding="utf-8", errors="replace")
                self.assertEqual([word for word in words if word in text], [], path.relative_to(ROOT).as_posix())
        self.assertIn("shader_activation::FreezeSource{}", read("apps/viewer/src/shader_activation_owner.cpp"))
        # The file that does it is linked by the tests only, and no other file names the library function.
        shared, tests_only = read("src/presentation/sources.cmake").split("set(EAWR_PRESENTATION_ROOT_ONLY_SOURCES")
        self.assertNotIn("shader_stage/source.cpp\"", shared)
        self.assertIn("shader_stage/source.cpp\"", tests_only)
        named = [path.relative_to(ROOT).as_posix() for folder in ("src", "include", "apps") for path in (ROOT / folder).rglob("*")
                 if path.suffix in (".cpp", ".hpp") and "vkd3d_shader_preprocess" in path.read_text(encoding="utf-8", errors="replace")]
        self.assertEqual(named, ["src/presentation/shader_stage/source.cpp"])

    def test_the_translator_runs_under_a_marker_and_names_are_escaped(self):
        owner = read("apps/viewer/src/shader_activation_owner.cpp")
        self.assertIn("guarded_operations(compiler_->operations(), guard)", owner)
        self.assertNotRegex(owner, r'"\s*\+\s*(effect\.)?input\.effect\b')

    def test_nothing_of_it_reaches_a_hash_a_handshake_or_a_save(self):
        # The look at the effect files and the panel are known to the viewer's start and their own files only.
        words = ("survey_effects", "select_mod_shaders", "ShaderFirstRun")
        found = set()
        for folder in ("src", "include", "apps"):
            for path in (ROOT / folder).rglob("*"):
                if path.suffix not in (".cpp", ".hpp", ".cmake"):
                    continue
                text = path.read_text(encoding="utf-8", errors="replace")
                if any(word in text for word in words):
                    found.add(path.relative_to(ROOT).as_posix())
        self.assertEqual(found, {
            "apps/viewer/src/map_mode_ready.cpp",
            "apps/viewer/src/shader_activation_owner.cpp",
            "apps/viewer/src/shader_activation_owner.hpp",
            "apps/viewer/src/shader_first_run_view.cpp",
            "apps/viewer/src/shader_first_run_view.hpp",
            "apps/viewer/src/shader_probe_mode.cpp",
            "apps/viewer/src/skirmish_setup_mode.cpp",
            "apps/viewer/src/unit_mode.cpp",
            "include/eawr/presentation/ui/shader_first_run.hpp",
            "include/eawr/scene/checked_effects.hpp",
            "src/presentation/ui/shader_first_run.cpp",
            "src/scene/checked_effects.cpp",
        })


if __name__ == "__main__":
    unittest.main()
