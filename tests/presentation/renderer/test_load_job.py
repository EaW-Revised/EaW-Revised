"""Exercise the viewer's production load scheduler without an engine or game data."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from native_cpp_fixture import compile_fixture, select_toolchain


class LoadJobContracts(unittest.TestCase):
    def test_order_cancellation_failure_and_heap_ownership(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest("requires a native C++20 fixture compiler")
        fixture = (ROOT / "tests/presentation/renderer/load_job_fixture.cpp.in").read_text(encoding="utf-8")
        runner = (ROOT / "apps/viewer/src/attract_runner.cpp").read_text(encoding="utf-8")
        start = runner.index("void free_battle() {") + len("void free_battle() {")
        depth, end = 1, start
        while depth:
            if runner[end] == "{":
                depth += 1
            elif runner[end] == "}":
                depth -= 1
            end += 1
        fixture = fixture.replace("__FREE_BATTLE__", runner[start:end - 1])
        header = (ROOT / "apps/viewer/src/load_job.hpp").as_posix()
        with tempfile.TemporaryDirectory(prefix="eawr-load-job-") as temporary:
            directory = Path(temporary)
            cpp, executable = directory / "load_job.cpp", directory / "load_job.exe"
            cpp.write_text(fixture.replace('"load_job.hpp"', f'"{header}"'), encoding="utf-8")
            compile_fixture(toolchain, cpp, executable)
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("heap ownership PASS", ran.stdout)

    def test_offloaded_stages_run_on_one_worker_and_cancel(self):
        toolchain = select_toolchain()
        if toolchain is None:
            self.skipTest("requires a native C++20 fixture compiler")
        fixture = (ROOT / "tests/presentation/renderer/offloaded_stages_fixture.cpp.in").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory(prefix="eawr-offloaded-stages-") as temporary:
            directory = Path(temporary)
            cpp, executable = directory / "offloaded_stages.cpp", directory / "offloaded_stages.exe"
            cpp.write_text(fixture.replace('"load_job.hpp"', f'"{(ROOT / "apps/viewer/src/load_job.hpp").as_posix()}"')
                           .replace('"offloaded_stages.hpp"', f'"{(ROOT / "apps/viewer/src/offloaded_stages.hpp").as_posix()}"'),
                           encoding="utf-8")
            compile_fixture(toolchain, cpp, executable, (str(ROOT / "include"),))
            ran = subprocess.run([str(executable)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn("OffloadedStages order, failure, cancel, recording and poll PASS", ran.stdout)

    def test_attract_offload_is_gated_and_stages_stay_off_the_engine(self):
        # The worker runs the stages before the setup; they must name no engine object (checklist 1) and no view options.
        local = (ROOT / "apps/viewer/src/battle_source_local.cpp").read_text(encoding="utf-8")
        worker_stages = local.split("stages.push_back", 1)[1].split("// 5: the setup", 1)[0]
        internal = (ROOT / "apps/viewer/src/battle_source_internal.hpp").read_text(encoding="utf-8")
        self.assertIn("local_worker_stages = 5;", internal)
        # `stages.push_back` calls of the worker part: the first one is consumed by the split above.
        self.assertEqual(worker_stages.count("stages.push_back") + 1, 5)
        for forbidden in ("godot::", "UtilityFunctions", "RenderingServer", "ResourceLoader", "MenuTimeline",
                          "options_.attract_ai", "options_.skirmish.map", "draw_bindings_"):
            self.assertNotIn(forbidden, worker_stages, forbidden)
        # The stage bodies read no option of the view: what they need is copied on the main thread.
        bodies = worker_stages.split("// 4: the AI scripts", 1)[1].split("stages.push_back", 1)[1]
        self.assertNotIn("options_.", bodies)
        stages = (ROOT / "apps/viewer/src/offloaded_stages.hpp").read_text(encoding="utf-8")
        for forbidden in ("godot::", "godot_cpp", "MenuTimeline"):
            self.assertNotIn(forbidden, stages)
        prepare = (ROOT / "apps/viewer/src/live_session_prepare.cpp").read_text(encoding="utf-8")
        self.assertIn("options_.load_offload ?", prepare)
        self.assertIn("poll(std::chrono::microseconds(0))", prepare)
        self.assertIn("wait_load_worker();", prepare)
        self.assertIn("OffloadedStages::run_guarded(stage, run->failure)", prepare)
        ready = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        self.assertIn("load_offload = separate", ready)

    def test_early_preparation_builds_the_scripts_for_single_player_only(self):
        local = (ROOT / "apps/viewer/src/battle_source_local.cpp").read_text(encoding="utf-8")
        early = local.split("std::optional<SkirmishEarly> prepare_skirmish_head(", 1)[1].split("\n}\n", 1)[0]
        scripts = early.split("prep->head_done = true;", 1)[1]
        self.assertLess(scripts.index("if (!request.multiplayer)"), scripts.index("head_scoring("))
        self.assertLess(scripts.index("head_scoring("), scripts.index("head_ai_scripts("))
        # Each part stops for a dropped preparation; a failed part is left for its own stage, which reports it.
        self.assertEqual(scripts.count("if (cancelled.load()) return std::nullopt;"), 2)
        # The stages use the same functions, so a battle gets the same scripts either way; a part that exists is not built twice.
        stages = local.split("// 4: the AI scripts", 1)[1].split("// 5: the setup", 1)[0]
        self.assertIn("head_scoring(**holder,", stages)
        self.assertIn("head_ai_scripts(**holder,", stages)
        self.assertIn("if (prep.scoring) return true;", local)
        self.assertIn("if (prep.ai) return true;", local)
        self.assertNotIn("BattleScoring::create", stages)

    def test_early_preparation_makes_the_effects_beside_the_scripts(self):
        def source(name):
            return (ROOT / "apps/viewer/src" / name).read_text(encoding="utf-8")

        local = source("battle_source_local.cpp")
        early = local.split("std::optional<SkirmishEarly> prepare_skirmish_head(", 1)[1].split("\n}\n", 1)[0]
        scripts = early.split("prep->head_done = true;", 1)[1]
        # Single player only, on its own thread before the scripts, into the preparation's model store; joined or handed over last.
        order = [scripts.index(text) for text in ("if (!request.multiplayer)", "std::make_shared<BattleEffectsAhead>(",
                 "store = params.store", "head_scoring(", "head_ai_scripts(", "finish_or_hand_over(*prep->effects")]
        self.assertEqual(order, sorted(order))
        # The job retains both immutable inputs while the load worker transfers its own handles.
        self.assertIn("tables = prep->tables, session = prep->content", scripts)
        self.assertIn("data->prepare_data(*tables, session->combat", scripts)
        for header in ("battle_source_internal.hpp", "live_session_view.hpp"):
            self.assertIn("std::shared_ptr<const units::UnitTables> tables_", source(header))
            self.assertIn("std::shared_ptr<const skirmish::SessionContent> content_", source(header))
        stages = local.split("// 4: the AI scripts", 1)[1]
        self.assertNotIn("wait_inputs_read(", stages)
        self.assertLess(stages.index("(*holder)->effects->stop()"), stages.index("tables_ = std::move(tables);"))
        self.assertLess(stages.index("tables_ = std::move(tables);"), stages.index("effects_ahead_ = std::move(local->effects);"))
        # Declared last, so a dropped preparation stops the job before its tables go away.
        prep = local.split("struct LocalPrep final {", 1)[1].split("\n};", 1)[0]
        self.assertTrue(prep.rstrip().endswith("std::shared_ptr<BattleEffectsAhead> effects;"))
        # The battle adopts that data, or makes its own.
        load = source("map_mode_ready_population.cpp")
        self.assertIn("effects_job->ahead = state.live_session->take_effects_ahead();", load)
        self.assertIn("if (!effects_job->ahead) effects_job->own =", load)
        order = [load.index(text) for text in ("!ahead->done()", "state->battle_effects->adopt(",
                 "state->battle_effects->finish_prepare()", "state->live_session->attach_projectile_models(")]
        self.assertEqual(order, sorted(order))
        order = [load.index(text) for text in ("live section battle input and fog", "live section battle fog",
                 "state.prepare_battle_audio(", "join_battle_effects(state, queue_copy, *effects_job)")]
        self.assertEqual(order, sorted(order))
        # The data half names no engine object.
        for forbidden in ("godot::", "godot_cpp", "backend_", "MenuTimeline"):
            self.assertNotIn(forbidden, source("battle_effects_data.hpp"))

    def test_mode_cancels_before_renderer_teardown_and_gameplay_stays_synchronous(self):
        assets = (ROOT / "apps/viewer/src/map_mode_assets.cpp").read_text(encoding="utf-8")
        teardown = assets.split("MapMode::State::~State() {", 1)[1].split("\n    }", 1)[0]
        self.assertLess(teardown.index("ready_load.reset();"), teardown.index("space.reset();"))
        source = (ROOT / "apps/viewer/src/map_mode_ready.cpp").read_text(encoding="utf-8")
        ready = source.split("bool MapMode::ready(", 1)[1].split("void MapMode::begin_ready", 1)[0]
        self.assertIn("job.run_to_completion()", ready)
        self.assertNotIn("run_for(", ready)
        advance = source.split("MapMode::ReadyStatus MapMode::advance_ready(const bool input_pending)", 1)[1]
        self.assertIn("job.run_for(std::chrono::milliseconds(8), input_pending)", advance)


if __name__ == "__main__":
    unittest.main()
