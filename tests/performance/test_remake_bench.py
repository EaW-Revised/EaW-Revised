"""Keep benchmark summaries honest when a rig output is missing or incomplete."""
import argparse
import contextlib
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import types
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("remake_bench", ROOT / "tools/performance/remake_bench.py")
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)
sys.path.insert(0, str(ROOT / "tools/performance"))
import build_toolset  # noqa: E402


class CalibrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("calibration", ROOT / "tools/calibration.py")
        cls.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.tool)

    def test_calibration_list_is_order_independent_and_split_by_id(self):
        types = [dict(name=name, categories=[name], cost=cost, station=False, hero=False, carrier=False)
                 for name, cost in (("fast", 20), ("heavy", 30))]
        types.extend(dict(types[0], name=kind, **{kind: True}) for kind in ("station", "hero", "carrier"))
        fights = self.tool.generate(dict(data="fixture", types=types))
        self.assertEqual(fights, self.tool.generate(dict(data="fixture", types=types[::-1])))
        self.assertEqual(len(fights), 800)
        self.assertEqual([f["id"] for f in fights if f["held_out"]], list(range(3, 800, 4)))
        self.assertTrue(all(len(set(f["seeds"])) == 3 for f in fights))
        self.assertEqual({f["categories"] for f in fights if f["categories"]},
                         {(a, b) for a in ("fast", "heavy") for b in ("fast", "heavy")})
        self.assertEqual({f["group"] for f in fights},
                         {"1:1", "1.5:1", "2:1", "4:1", "station", "hero", "carrier", "mixed"})
        mixed = [f for f in fights if f["group"] == "mixed"]
        self.assertEqual(len(mixed), 264)
        self.assertEqual({f["odds"] for f in mixed}, {"1", "3/2", "2", "4"})
        units = {u["name"]: u for u in types}
        for fight in mixed:
            for roster, total in zip(fight["rosters"], fight["value"]):
                self.assertEqual({units[name]["categories"][0] for name in roster}, {"fast", "heavy"})
                self.assertEqual(sum(units[name]["cost"] for name in roster), total)
                self.assertLessEqual(len(roster), 16)

    def test_calibration_excludes_training_variants_and_reconsiders_the_attacker(self):
        cheap = dict(name="small", cost=1, station=False, hero=False, carrier=False, categories=["light"])
        heavy = dict(cheap, name="large", cost=40)
        station = dict(cheap, name="base", cost=80, station=True)
        variants = [dict(station, name="base_" + suffix) for suffix in ("Tutorial", "training", "Death_Clone", "prop")]
        variants.append(dict(cheap, name="planet_targeted", categories=["SUPER"]))
        fights = self.tool.generate(dict(data="fixture", types=[cheap, heavy, station, *variants]))
        for fight in fights:
            left, right = fight["rosters"]
            self.assertTrue(set(left + right) <= {"small", "large", "base"})
            if fight["group"] == "station":
                self.assertEqual(right, ["base"])
                self.assertEqual(set(left), {"large"})
                self.assertEqual(fight["value"][0] / fight["value"][1],
                                 {"1": 1, "3/2": 1.5, "2": 2, "4": 4}[fight["odds"]])

    def test_stock_averages_distinct_campaign_seeds(self):
        calls = []

        def ask(seed, rosters):
            calls.append((seed, rosters))
            return dict(winner=1 if seed <= rosters else 2, lost=[seed, 2 * seed])

        fights = [dict(id=0, rosters=12), dict(id=1, rosters=8)]
        first, second = self.tool.stock_predictions(fights, ask)
        self.assertEqual(calls, [(seed, n) for seed in range(1, 17) for n in (12, 8)])
        self.assertEqual(first["win_share"], [0.75, 0.25])
        self.assertEqual(first["lost"], [8.5, 17])
        self.assertEqual([first["winner"], second["winner"]], [1, 0])

    def test_calibration_join_and_decisive_threshold(self):
        row = dict(id=1, mode="fight", version="build", data="fixture", limit=10, list="manifest")
        self.assertEqual(self.tool.index([row, row], "manifest", "fight"), {1: row})
        with self.assertRaises(ValueError):
            self.tool.index([row, dict(row, runs=[])], "manifest", "fight")
        answer = dict(winner=1, lost=[20, 40])
        decided = [dict(winner=1, lost=[10, 50])] * 3
        split = [*decided[:2], dict(decided[2], winner=2)]
        samples = [(dict(value=[100, 50]), runs, answer) for runs in (decided, split)]
        self.assertEqual(self.tool.metrics(samples), "2 1/1 100.00% 10.00 20.00")

    def test_calibration_contact_and_timeouts(self):
        fight = dict(id=0, data="fixture", group="pair", held_out=False, seeds=[1, 2, 3],
                     rosters=[[0], [1]], value=[100, 50])
        run = dict(seed=1, winner=1, lost=[0, 50], survivors=[[0], []], state="hash", ticks=20,
                   first_damage_tick=10, first_loss_tick=20, closest_tick=7, closest_distance_raw=42)
        timeout = dict(run, seed=3, winner=0, lost=[0, 0], survivors=[[0], [0]],
                       first_damage_tick=None, first_loss_tick=None)
        row = dict(id=0, mode="fight", version="build", data="fixture", limit=20, list="manifest",
                   runs=[run, dict(run, seed=2, first_damage_tick=4), timeout])
        with self.assertRaisesRegex(ValueError, "mixed"):
            self.tool.index([row, dict(row, id=1, limit=21)], "manifest", "fight")
        args = argparse.Namespace(results="results", answers="answers")
        answer = dict(id=0, list="manifest", winner=1, lost=[0, 50])
        output = io.StringIO()
        with mock.patch.object(self.tool, "read", side_effect=[[row], [answer]]), contextlib.redirect_stdout(output):
            self.tool.score(args, [fight], "manifest")
        report = output.getvalue()
        self.assertIn("training pair 1 0/0 n/a 0.00 33.33 13 16", report)
        self.assertIn("timeouts 1/3", report)
        self.assertIn("limit id=0 seed=3 closest_tick=7 closest_distance_raw=42 timeout", report)
        self.assertIn("limit id=0 seed=1 closest_tick=7 closest_distance_raw=42 decided", report)


class RemakeBenchTests(unittest.TestCase):
    def test_rejections_match_the_recipes_actual_tick_and_owner(self):
        native = self.native_start()["live_session"]
        other = "EAWR-SIM-0309 command (tick 5, player 1, sequence 3): unit_not_live"
        fixture = "EAWR-SIM-0309 command (tick 5, player 2, sequence 4): unit_not_live"
        native["rejected"] = [other, fixture]
        result = bench.order_rejections(native, dict(orders=["5:attack_move:305@20,10,0"]))
        self.assertEqual(result["fixture_order_rejections"], [fixture])
        self.assertEqual(result["ai_order_rejections"], [other])
        self.assertEqual(result["unattributed_order_rejections"], [])

    def test_later_ai_rejections_do_not_invalidate_accepted_fixture_orders(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            native = self.native_start()
            recipe = bench.engagement_recipe(native)
            later = "EAWR-SIM-0309 command (tick 961, player 2, sequence 1020): 1 of 1 unit orders rejected (first: ability_unavailable)"
            fixture = "EAWR-SIM-0309 command (tick 1, player 1, sequence 1): 1 of 2 unit orders rejected (first: unit_not_live)"
            native["live_session"]["rejected"] = [later]
            (root / "exit-codes.txt").write_text("stock-bespin 0\n")
            (root / "stock-bespin.csv").write_text("tick,wall_frame_ms,projectiles\n600,20,1\n2300,30,1\n")
            (root / "_spec.json").write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=dict(engagement=recipe))])))
            path = root / "stock-bespin.json"
            path.write_text(json.dumps(native))
            row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertNotIn("measurement_error", row)
            self.assertEqual(row["ai_order_rejections"], [later])
            self.assertEqual(row["fixture_order_rejections"], [])
            native["live_session"]["rejected"].append(fixture)
            path.write_text(json.dumps(native))
            row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertIn("scripted fixture", row["measurement_error"])
            self.assertEqual(row["fixture_order_rejections"], [fixture])
            self.assertEqual(row["ai_order_rejections"], [later])
            native["live_session"]["rejected"] = ["unrecognized rejection diagnostic"]
            path.write_text(json.dumps(native))
            row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertIn("unattributed", row["measurement_error"])

    def test_bounded_logger_window_does_not_shift_with_first_contact(self):
        name = "raw-late-fleet60-file-control"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "exit-codes.txt").write_text(name + " 0\n")
            (root / (name + ".csv")).write_text(
                "frame,tick,wall_frame_ms,projectiles\n1000,500,10,0\n1100,550,20,1\n1400,700,30,2\n")
            (root / "_spec.json").write_text(json.dumps(dict(runs=[dict(name=name,
                benchmark=dict(window=[1200, 3500], log_mode="file"))])))
            (root / (name + ".log")).write_text("")
            row = bench.analyse_scene(root, name, bench.SCENES[name])
            self.assertEqual(row["window_ticks"], [500, 700])
            self.assertEqual(row["frames_window"], 3)
            self.assertTrue(row["combat_projectiles_observed"])
            self.assertTrue(row["analysis_window_post_hoc"])
            self.assertEqual(row["recorded_protocol_window"], [1200, 3500])

    def test_log_growth_brackets_the_selected_frame_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "x.observer.csv").write_text("frame,wall_frame_ms\n0,0\n1,1000\n2,1000\n3,1000\n")
            (root / "x.observer-startup.json").write_text("{}")
            (root / "x.proc.info").write_text("logical_processors=4")
            os.utime(root / "x.observer-startup.json", (1000, 1000))
            os.utime(root / "x.proc.info", (999.9, 999.9))
            (root / "x.proc.csv").write_text("elapsed_ms,log_bytes,log_error_markers,shader_limit_errors,log_tracking_valid\n0,10,1,0,1\n1000,20,3,1,1\n2000,30,5,2,1\n3000,40,8,4,1\n")
            result = bench.window_log_stats(root, "x", [{"frame": "1"}, {"frame": "2"}])["log_growth_window"]
            self.assertEqual(result["elapsed_ms"], [0, 3000])
            self.assertEqual(result["bytes"], 30)
            self.assertEqual(result["bytes_per_s"], 10)
            self.assertEqual(result["log_error_markers"], 7)
            self.assertEqual(result["shader_limit_errors"], 4)
            self.assertEqual(result["observer_boundary_indices"], [0, 2])
            self.assertIn("approximate", result["alignment"])
            (root / "x.proc.csv").write_text("elapsed_ms,log_bytes\n0,10\n1000,20\n2000,30\n3000,40\n")
            legacy = bench.window_log_stats(root, "x", [{"frame": "1"}, {"frame": "2"}])["log_growth_window"]
            self.assertIsNone(legacy["log_error_markers"])

    def test_native_log_window_uses_preceding_post_draw_intervals(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "x.observer.csv").write_text("frame,wall_frame_ms\n0,0\n1,500\n2,700\n3,900\n4,1100\n")
            (root / "x.observer-startup.json").write_text("{}")
            (root / "x.proc.info").write_text("logical_processors=4")
            os.utime(root / "x.observer-startup.json", (1000, 1000))
            os.utime(root / "x.proc.info", (999.9, 999.9))
            (root / "x.proc.csv").write_text("elapsed_ms,log_bytes\n" + "".join(f"{i*500},{(i+1)*10}\n" for i in range(8)))
            window = [dict(frame="3", wall_frame_ms="700"), dict(frame="4", wall_frame_ms="900")]
            result = bench.window_log_stats(root, "x", window, native_begin_frame=True)["log_growth_window"]
            self.assertEqual(result["observer_boundary_indices"], [1, 3])
            self.assertEqual(result["elapsed_ms"], [500, 2500])
            self.assertEqual(result["bytes"], 40)
            self.assertEqual(result["clock_check"]["absolute_difference_ms"]["median"], 0)
            window[1]["wall_frame_ms"] = "1000"
            invalid = bench.window_log_stats(root, "x", window, native_begin_frame=True)
            self.assertNotIn("log_growth_window", invalid)
            self.assertIn("alignment", invalid["log_window_error"])

    def test_logger_controls_share_scene_args_and_use_prepared_source(self):
        self.assertEqual(len(bench.select("logger-control")), 3)
        for source in ("remake-menu", "raw-late-fleet60", "remake-dev4"):
            for mode in ("file", "pipe", "nul"):
                scene = bench.SCENES[f"{source}-{mode}-control"]
                if source != "raw-late-fleet60":
                    self.assertEqual(scene["args"], bench.SCENES[source]["args"])
                self.assertEqual(scene["log_mode"], mode)
        controls = [bench.SCENES[f"raw-late-fleet60-{mode}-control"] for mode in ("file", "pipe", "nul")]
        self.assertTrue(all(s["args"] == controls[0]["args"] for s in controls))
        self.assertTrue(all(s["window"] == (500, 700) and s["ticks"] == 750 for s in controls))
        args = controls[0]["args"]
        self.assertEqual(args[args.index("--eawr-live-ticks") + 1], "750")
        self.assertEqual(args[args.index("--eawr-live-capture-ticks") + 1], "0,750")
        self.assertEqual(bench.SCENES["raw-late-fleet60"]["window"], (1200, 3500))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "remake-dev4.json").write_text(json.dumps(self.native_start()))
            loaded = bench.load_preparations(path, ["remake-dev4-nul-control"])
            self.assertEqual(loaded["remake-dev4-nul-control"], self.native_start())

    @staticmethod
    def native_start():
        return dict(live_session=dict(start_seed=4645, start_map="data/art/maps/fixture.ted", start_map_sha256="a" * 64,
                    start_fleet=[dict(entity=91, player=1, type="A", position=[-100, 40, 0]),
                                 dict(entity=7, player=1, type="A", position=[-90, 30, 0]),
                                 dict(entity=305, player=2, type="B", position=[150, -30, 0])],
                    start_markers=[dict(player=1, use="spawn", position=[-100, 40, 0]),
                                   dict(player=2, use="spawn", position=[140, -20, 0])]))

    def test_menu_uses_frame_window_and_actual_distribution(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "exit-codes.txt").write_text("remake-menu 0\n")
            (root / "remake-menu.observer.csv").write_text(
                "frame,tick,wall_frame_ms,draw_calls\n599,1000,900,1\n600,0,10,2\n601,0,20,3\n3500,0,30,4\n3501,0,800,1\n")
            row = bench.analyse_scene(root, "remake-menu", bench.SCENES["remake-menu"])
            self.assertNotIn("measurement_error", row)
            self.assertEqual(row["result_median_frame_ms"], 20)
            self.assertEqual(row["result_p95_frame_ms"], 30)
            self.assertEqual(row["frames_window"], 3)
            self.assertIsNone(row["main_ms"]["median"])
            json.dumps(row, allow_nan=False)

    def test_aggregate_mean_is_never_a_median(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "remake-menu.json").write_text('{"frame_ms_mean": 42}')
            row = bench.analyse_scene(root, "remake-menu", bench.SCENES["remake-menu"])
            self.assertNotIn("result_median_frame_ms", row)
            self.assertIn("measurement_error", row)

    def test_short_or_failed_native_run_is_invalid(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "stock-bespin.csv").write_text("tick,wall_frame_ms\n600,10\n1000,20\n")
            (root / "exit-codes.txt").write_text("stock-bespin 0\n")
            row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertIn("measurement_error", row)
            (root / "stock-bespin.csv").write_text("tick,wall_frame_ms\n600,10\n2300,20\n")
            (root / "exit-codes.txt").write_text("stock-bespin 1\n")
            self.assertIn("measurement_error", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"]))

    def test_floor_stop_is_reported_as_a_memory_result(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "remake-dev4.floor.json").write_text(json.dumps({"result": "floor-stop",
                "free_bytes": 4000000000, "private_bytes": 9000000000, "floor_bytes": 4294967296}))
            row = bench.analyse_scene(root, "remake-dev4", bench.SCENES["remake-dev4"])
            self.assertIn("4 GiB", row["measurement_error"])
            self.assertEqual(row["floor_stop"]["private_bytes"], 9000000000)

    def test_missing_requested_scene_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "_spec.json").write_text('{"runs": [{"name": "stock-bespin"}]}')
            self.assertFalse(bench.analyse(root, {}))
            result = json.loads((root / "results.json").read_text())
            self.assertFalse(result["valid"])
            self.assertEqual(result["scenes"][0]["scene"], "stock-bespin")

    def test_mod_chain_must_be_explicit_and_hosts_are_bounded(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(SystemExit):
                bench.write_spec(Path(tmp) / "spec.json", ["remake-menu"], "audio")
        with self.assertRaises(SystemExit):
            bench.run(argparse.Namespace(machine=["local"]))

    def test_nonfinite_values_are_missing(self):
        self.assertEqual(bench.column([{"x": "nan"}, {"x": "inf"}, {"x": "12"}], "x"), [12])
        self.assertIsNone(bench.stats([])["p95"])

    def test_raw_scaling_has_exact_added_counts_and_separate_roots(self):
        self.assertEqual(len(bench.select("raw-late-fleet")), 3)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "spec.json"
            with self.assertRaises(SystemExit):
                bench.write_spec(path, bench.select("raw-late-fleet"), "audio", mod_root="wrong-mod")
            bench.write_spec(path, bench.select("raw-late-fleet"), "free", raw_mod_root="raw-fixture", prepare=True)
            data = json.loads(path.read_text())
            for size, run in zip((15, 30, 60), data["runs"]):
                self.assertEqual(run["benchmark"]["window"], [1200, 3500])
                self.assertEqual(run["benchmark"]["ticks"], 1)
                self.assertEqual(len(run["benchmark"]["fleets"]["1"]), size)
                self.assertEqual(len(run["benchmark"]["fleets"]["2"]), size)
                self.assertEqual(run["args"][run["args"].index("--eawr-mod-root") + 1], "raw-fixture")
                self.assertNotIn("wrong-mod", run["args"])

    def test_raw_without_observed_combat_is_not_a_fleet_fight_measurement(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            name = "raw-late-fleet15"
            fleet = [dict(player=player, type=kind) for player, names in bench.SCENES[name]["fleets"].items()
                     for kind in names]
            report = root / f"{name}.json"
            report.write_text(json.dumps(dict(live_session=dict(start_fleet=fleet, free_starting_forces=[]))))
            (root / "exit-codes.txt").write_text(f"{name} 0\n")
            trace = root / f"{name}.csv"
            trace.write_text("tick,wall_frame_ms,projectiles\n1200,20,0\n3500,30,0\n")
            self.assertIn("engagement", bench.analyse_scene(root, name, bench.SCENES[name])["measurement_error"])
            trace.write_text("tick,wall_frame_ms,projectiles\n1200,20,1\n3500,30,1\n")
            self.assertNotIn("measurement_error", bench.analyse_scene(root, name, bench.SCENES[name]))
            report.write_text(json.dumps(dict(live_session=dict(start_fleet=fleet[:-1], free_starting_forces=[]))))
            self.assertIn("fleet definition", bench.analyse_scene(root, name, bench.SCENES[name])["measurement_error"])

    def test_completed_scene_on_input_desktop_is_invalid(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "exit-codes.txt").write_text("stock-bespin 0\n")
            (root / "stock-bespin.csv").write_text("tick,wall_frame_ms,projectiles\n600,20,1\n2300,30,1\n")
            receipt = root / "rig.json"
            # The engine guard needs the run's pins: the shipped patched engine (tools/engine_pins.json default).
            (root / "engine-pins.json").write_text(json.dumps({"label": "eawr-b664db561-ltofull", "files": {
                "Godot_v4.7.2-stable_win64.exe": "e3a5e966bb89c1ac6d1c37193e414aa97e2049fec93340105ef4f4dbdd46403c",
                "Godot_v4.7.2-stable_win64_console.exe": "29af97c70f04c3c07ffb9dc1c95a8b1b59c4ace9aff6663c684bc8b527cba0a0"}}))
            receipt.write_text('{"machine":"fixture", "privateDesktop":false, "timedOut":false}')
            self.assertFalse(bench.analyse(root, {}))
            self.assertIn("private desktop", json.loads((root / "results.json").read_text())["protocol_errors"][0])
            receipt.write_text('{"machine":"fixture", "privateDesktop":true, "timedOut":false}')
            self.assertTrue(bench.analyse(root, {}))

    def test_owner_dev4_and_render_thread_protocol(self):
        def without_empire_fleet(args):
            result = list(args)
            index = next(i for i in range(len(result) - 1)
                         if result[i] == "--eawr-skirmish-fleet" and result[i + 1].startswith("2:"))
            del result[index:index + 2]
            return result
        common = without_empire_fleet(bench.SCENES["remake-dev4"]["args"])
        for count in (1, 2, 4):
            self.assertEqual(without_empire_fleet(bench.SCENES[f"remake-dev{count}"]["args"]), common)
            self.assertEqual(bench.SCENES[f"remake-dev{count}"]["ticks"], 1500)
            self.assertEqual(bench.SCENES[f"remake-dev{count}"]["window"], (600, 1400))
            self.assertTrue(bench.SCENES[f"remake-dev{count}"]["fixed_window"])
        scene = bench.SCENES["remake-dev4"]
        self.assertEqual(scene["ticks"], 1500)
        self.assertEqual(scene["args"][scene["args"].index("--eawr-profile") + 1], "remake")
        self.assertEqual(scene["args"][scene["args"].index("--eawr-live-ticks") + 1], "1500")
        self.assertEqual(scene["args"][scene["args"].index("--eawr-live-capture-ticks") + 1], "0")
        self.assertEqual(scene["fleets"][1], bench.TARGETS)
        self.assertEqual(scene["fleets"][2], bench.FIGHT * 4)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "spec.json"
            bench.write_spec(path, ["remake-dev4"], "free", mod_root="fixture", prepare=True)
            run = json.loads(path.read_text())["runs"][0]
            self.assertEqual((Path(tmp) / "settings/uncapped.txt").read_text(),
                             "eawr-settings 1\nvideo.vsync=0\nvideo.frame_rate_limit=0\n")
            self.assertEqual(run["engineArgs"][-2:], ["--render-thread", "separate"])
            self.assertEqual(run["benchmark"]["render_thread"], "separate")
            with self.assertRaisesRegex(ValueError, "owner census engagement"):
                bench.write_spec(path, ["remake-dev4"], "free", mod_root="fixture",
                                 preparations={"remake-dev4": self.native_start()})
            native = self.native_start()
            live = native["live_session"]
            live["start_map"] = "data/art/maps/korriban.ted"
            live["start_markers"] = [dict(player=p, use="spawn", position=[103.177246, -720.166992, 0])
                                     for p in (1, 2)]
            live["start_fleet"] = [dict(entity=e, player=1 if e <= 9 else 2, type="fixture",
                                        position=[103.177246, -720.166992, 0])
                                   for e in list(range(2, 10)) + list(range(11, 18))]
            bench.write_spec(path, ["remake-dev4"], "free", mod_root="fixture",
                             preparations={"remake-dev4": native})
            run = json.loads(path.read_text())["runs"][0]
            self.assertEqual(run["driverArgs"]["freeFloorGiB"], 4)
            orders = [run["args"][i + 1] for i, value in enumerate(run["args"]) if value == "--eawr-live-order"]
            self.assertEqual(orders, ["1:attack_move:2+3+4+5+6+7+8+9@103.177246,-720.166992,0",
                                      "1:attack_move:11+12+13+14+15+16+17@103.177246,-720.166992,0"])
            # Same-host A/B arms: every scene runs once per arm and repeat, the arm order rotating, each run with its own files.
            arms = bench.parse_arms(["off=", "on=--eawr-frame-diag --eawr-frame-diag-csv {out}/x.csv"])
            bench.write_spec(path, ["remake-dev4"], "free", mod_root="fixture",
                             preparations={"remake-dev4": native}, arms=arms, arm_repeats=3)
            runs = json.loads(path.read_text())["runs"]
            self.assertEqual([r["name"] for r in runs], [f"remake-dev4--{a}--{n}" for n, order in
                             ((1, "off on"), (2, "on off"), (3, "off on")) for a in order.split()])
            self.assertEqual(runs[1]["args"][-3:], ["--eawr-frame-diag", "--eawr-frame-diag-csv", "{out}/x.csv"])
            self.assertIn("{out}/remake-dev4--off--1.csv", runs[0]["args"])
            self.assertNotIn("--eawr-frame-diag", runs[0]["args"])
            with self.assertRaises(SystemExit):
                bench.parse_arms(["only="])
            camera = bench.ET.parse(Path(tmp) / "engagement/remake-dev4.xml").getroot()
            self.assertAlmostEqual(float(camera.find("initial").attrib["target_x"]), 103.177246)
            self.assertAlmostEqual(float(camera.find("initial").attrib["target_y"]), -720.166992)

    def test_separate_mode_requires_engine_log_proof(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "_spec.json").write_text(json.dumps({"runs": [{"name": "stock-bespin",
                "benchmark": {"render_thread": "separate"}}]}))
            row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertFalse(row["render_thread_observed"])
            (root / "stock-bespin.log").write_text("WARNING: The separate rendering thread feature is experimental")
            row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertTrue(row["render_thread_observed"])

    def test_engagement_commands_both_owners_and_fixes_camera_at_native_midpoint(self):
        native = self.native_start()
        recipe = bench.engagement_recipe(native)
        self.assertEqual(recipe["center"], [20, 10])
        self.assertEqual(recipe["orders"], ["1:attack_move:7+91@20.000000,10.000000,0",
                                             "1:attack_move:305@20.000000,10.000000,0"])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "spec.json"
            bench.write_spec(path, ["stock-bespin"], "free", preparations={"stock-bespin": native})
            spec = json.loads(path.read_text())
            run = spec["runs"][0]
            args = run["args"]
            self.assertEqual(args[args.index("--eawr-diagnostic-vsync") + 1], "0")
            self.assertEqual(args[args.index("--eawr-diagnostic-max-fps") + 1], "0")
            self.assertEqual(args[args.index("--eawr-live-audio-pace") + 1], "off")
            self.assertEqual(args[args.index("--eawr-settings-file") + 1], "{in}/settings/uncapped.txt")
            self.assertEqual((Path(spec["inputs"]["settings"]) / "uncapped.txt").read_text(),
                             "eawr-settings 1\nvideo.vsync=0\nvideo.frame_rate_limit=0\n")
            self.assertEqual(run["engineArgs"], ["--max-fps", "0", "--render-thread", "separate", "--script", "{in}/observer/menu-observer.gd"])
            self.assertEqual(run["benchmark"]["observer"], "buffered-post-draw-v2")
            observer = (Path(tmp) / "observer/menu-observer.gd").read_text()
            self.assertNotIn(".flush()", observer)
            self.assertIn("root.tree_exiting.connect(write_trace)", observer)
            camera = bench.ET.parse(Path(tmp) / "engagement/stock-bespin.xml").getroot()
            self.assertEqual(camera.attrib["map_sha256"], "a" * 64)
            self.assertEqual(float(camera.find("initial").attrib["target_x"]), 20)
            self.assertEqual(float(camera.find("initial").attrib["target_y"]), 10)
        native["live_session"]["start_seed"] = 99
        with self.assertRaises(ValueError):
            bench.engagement_recipe(native)

    def test_free_protocol_rejects_caps_and_an_unaccepted_start(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            native = self.native_start()
            identity = bench.start_identity(native)
            (root / "exit-codes.txt").write_text("stock-bespin 0\n")
            (root / "stock-bespin.json").write_text(json.dumps(native))
            (root / "_spec.json").write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=dict(
                pacing="free", engagement=dict(start_identity=identity)))])))
            trace = root / "stock-bespin.csv"
            header = "tick,wall_frame_ms,projectiles,engine_max_fps,vsync_mode\n"
            trace.write_text(header + "600,20,1,60,1\n700,20,1,60,1\n2300,30,1,60,1\n")
            self.assertIn("uncapped", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            trace.write_text(header + "600,20,1,0,0\n700,20,1,0,0\n2300,30,1,0,0\n")
            observer = root / "stock-bespin.observer.csv"
            observer.write_text("frame,engine_max_fps,vsync_mode\n0,0,0\n1,60,0\n2,0,0\n")
            self.assertIn("uncapped", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            observer.write_text("frame,engine_max_fps,vsync_mode\n0,0,0\n1,0,0\n2,0,0\n")
            # Native clocks must qualify independently of clean post-draw clocks,
            # including a single bad or missing sample outside the tick window.
            for fps, vsync in [(120, 0), (0, 1), ("", 0)]:
                with self.subTest(fps=fps, vsync=vsync):
                    trace.write_text(header + f"0,20,1,{fps},{vsync}\n600,20,1,0,0\n700,20,1,0,0\n2300,30,1,0,0\n")
                    self.assertIn("native CSV", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            trace.write_text(header + "600,20,1,0,0\n700,20,1,0,0\n2300,30,1,0,0\n")
            self.assertNotIn("measurement_error", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"]))
            native["live_session"]["start_fleet"][0]["entity"] = 92
            (root / "stock-bespin.json").write_text(json.dumps(native))
            self.assertIn("differs", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])

    def test_flushing_observer_protocol_is_invalid_even_with_completed_cap_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "exit-codes.txt").write_text("stock-bespin 0\n")
            (root / "stock-bespin.csv").write_text("tick,wall_frame_ms,projectiles,engine_max_fps,vsync_mode\n600,20,1,0,0\n700,20,1,0,0\n2300,30,1,0,0\n")
            (root / "stock-bespin.observer.csv").write_text("frame,engine_max_fps,vsync_mode\n0,0,0\n1,0,0\n2,0,0\n")
            spec = root / "_spec.json"
            definition = dict(phase="measure", pacing="free")
            spec.write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=definition)])))
            self.assertIn("periodic observer I/O", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            definition["observer"] = "buffered-post-draw-v2"
            spec.write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=definition)])))
            self.assertNotIn("measurement_error", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"]))
            definition["log_mode"] = "pipe"
            spec.write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=definition)])))
            self.assertIn("collector", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            (root / "stock-bespin.log").write_bytes(b"all output\n")
            receipt = dict(bytes=11, sha256=hashlib.sha256(b"all output\n").hexdigest(), exit_code=0, suppressed_bytes=0)
            (root / "stock-bespin.collector.json").write_text(json.dumps(receipt))
            self.assertNotIn("measurement_error", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"]))
            (root / "stock-bespin.proc.csv").write_text("elapsed_ms,private_bytes,cpu_seconds,log_bytes\n0,1000,0,0\n1000,1000,1,0\n")
            stale = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
            self.assertNotIn("measurement_error", stale)
            self.assertIn("stayed zero", stale["log_rate_error"])
            self.assertNotIn("log_growth_post_startup", stale)
            (root / "stock-bespin.log").write_bytes(b"truncated")
            self.assertIn("collector", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            definition["log_mode"] = "nul"
            spec.write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=definition)])))
            self.assertIn("NUL control", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])["measurement_error"])
            (root / "stock-bespin.log").unlink()
            self.assertNotIn("measurement_error", bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"]))

    def test_save_at_pairs_a_saving_and_a_loading_run_per_worker_count(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "spec.json"
            bench.write_spec(path, ["stock-bespin"], "free", preparations={"stock-bespin": self.native_start()})
            with self.assertRaisesRegex(ValueError, "inside its"):
                bench.save_load_spec(path, 2000, 600)
            bench.save_load_spec(path, 1500, 600)
            runs = {run["name"]: run for run in json.loads(path.read_text())["runs"]}
            self.assertEqual(sorted(runs), ["stock-bespin-w1-loaded", "stock-bespin-w1-saved",
                                            "stock-bespin-w8-loaded", "stock-bespin-w8-saved"])

            def value(run, flag):
                return run["args"][run["args"].index(flag) + 1]
            saved, loaded = runs["stock-bespin-w8-saved"], runs["stock-bespin-w8-loaded"]
            for run in (saved, loaded):
                self.assertEqual(value(run, "--eawr-live-workers"), "8")
                self.assertEqual(value(run, "--eawr-live-hashes"), "{out}/" + run["name"] + ".hashes.csv")
                self.assertEqual(value(run, "--eawr-perf-trace"), "{out}/" + run["name"] + ".csv")
                self.assertIn("--bench-label=" + run["name"], run["args"])
                self.assertEqual(value(run, "--eawr-map-camera-config"), "{in}/engagement/stock-bespin.xml")
            self.assertEqual(value(saved, "--eawr-live-save-at"), "1500:{out}/stock-bespin-w8.eawr-ckp")
            self.assertEqual(value(saved, "--eawr-live-ticks"), "2100")
            self.assertEqual(value(loaded, "--eawr-live-load"), "{out}/stock-bespin-w8.eawr-ckp")
            self.assertEqual(value(loaded, "--eawr-live-ticks"), "600")
            self.assertEqual(value(loaded, "--eawr-live-capture-ticks"), "1530")
            self.assertEqual(value(runs["stock-bespin-w1-saved"], "--eawr-live-workers"), "1")

            # The analysis: identical continuation and a first loaded frame in the battle with units.
            root = Path(tmp) / "rig"
            root.mkdir()
            (root / "_spec.json").write_text(path.read_text())
            (root / "exit-codes.txt").write_text("".join(f"{name} 0\n" for name in runs))
            for workers in ("1", "8"):
                (root / f"stock-bespin-w{workers}.eawr-ckp").write_bytes(b"x")
                hashes = {tick: f"h{tick}" for tick in range(1, 2101)}
                (root / f"stock-bespin-w{workers}-saved.hashes.csv").write_text(
                    "tick,sha256\n" + "".join(f"{t},{h}\n" for t, h in hashes.items()))
                (root / f"stock-bespin-w{workers}-loaded.hashes.csv").write_text(
                    "tick,sha256\n" + "".join(f"{t},{h if t > 1500 else ''}\n" for t, h in hashes.items()))
                for phase in ("saved", "loaded"):
                    (root / f"stock-bespin-w{workers}-{phase}.csv").write_text(
                        "tick,wall_frame_ms,units\n1501,12,40\n1800,10,38\n")
            self.assertTrue(bench.analyse_save_load(root, {}))
            result = json.loads((root / "save-load.json").read_text())
            self.assertEqual(result["pairs"][0]["loaded_first_frame"], dict(tick=1501, units=40, wall_frame_ms=12.0))
            self.assertEqual(result["pairs"][0]["hashes_compared"], 600)
            (root / "stock-bespin-w8-loaded.hashes.csv").write_text("tick,sha256\n2000,other\n")
            self.assertFalse(bench.analyse_save_load(root, {}))
            pair = json.loads((root / "save-load.json").read_text())["pairs"][1]
            self.assertEqual((pair["workers"], pair["hashes_equal"], pair["first_difference"]), (8, False, 1501))

    def test_from_save_reuses_a_cached_save_per_build_and_recipe(self):
        self.assertEqual(bench.from_save_tick("remake-korriban", None),
                         bench.SCENES["remake-korriban"]["window"][0] - bench.FROM_SAVE_LEAD)
        self.assertEqual(bench.from_save_tick("raw-late-fleet60", None), 1080)
        tick = bench.from_save_tick("stock-bespin", None)
        with self.assertRaisesRegex(ValueError, "inside its"):
            bench.from_save_tick("stock-bespin", 2400)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            artifact = root / "viewer-artifact.json"
            artifact.write_text(json.dumps(dict(sha256="d" * 64)))
            args = argparse.Namespace(viewer_artifact=str(artifact), plan_only=False, from_save=None,
                                      save_cache=str(root / "cache"), mod_root=None, raw_mod_root=None)
            preparations = {"stock-bespin": self.native_start()}
            out = root / "run"
            spec = out / "spec.json"
            bench.write_spec(spec, ["stock-bespin"], "free", preparations=preparations)

            # The recipe the cache is keyed by: the saving run of this build.
            bench.write_spec(root / "probe" / "save-spec.json", ["stock-bespin"], "free", preparations=preparations)
            bench.saving_spec(root / "probe" / "save-spec.json", {"stock-bespin": tick})
            saving = json.loads((root / "probe" / "save-spec.json").read_text())["runs"][0]
            args_of = saving["args"]
            self.assertEqual(args_of[args_of.index("--eawr-live-save-at") + 1], f"{tick}:{{out}}/stock-bespin.eawr-ckp")
            self.assertEqual(args_of[args_of.index("--eawr-live-ticks") + 1], str(tick + bench.FROM_SAVE_MARGIN))
            self.assertNotIn("--eawr-live-capture-ticks", args_of)
            self.assertFalse(saving["capture"])
            recipe = bench.save_recipe("stock-bespin", tick, saving, "d" * 64)
            self.assertNotEqual(recipe["key"], bench.save_recipe("stock-bespin", tick, saving, "e" * 64)["key"])
            self.assertNotEqual(recipe["key"], bench.save_recipe("stock-bespin", tick + 1, saving, "d" * 64)["key"])
            cached = root / "cache" / recipe["key"][:24] / "stock-bespin.eawr-ckp"
            cached.parent.mkdir(parents=True)
            cached.write_bytes(b"save")

            # A cache hit: no rig run, the measured run loads the staged save and keeps its window.
            def no_rig(*_):
                raise AssertionError("a cached save must not start a rig run")
            original = bench.invoke_rig
            bench.invoke_rig = no_rig
            try:
                self.assertEqual(bench.prepare_saves(args, ["stock-bespin"], preparations, spec, out), 0)
            finally:
                bench.invoke_rig = original
            measured = json.loads(spec.read_text())
            run = measured["runs"][0]
            values = run["args"]
            self.assertEqual(values[values.index("--eawr-live-load") + 1], "{in}/saves/stock-bespin.eawr-ckp")
            self.assertEqual(values[values.index("--eawr-live-ticks") + 1], str(bench.SCENES["stock-bespin"]["ticks"] - tick))
            self.assertEqual(values[values.index("--eawr-live-capture-ticks") + 1], str(bench.SCENES["stock-bespin"]["ticks"]))
            self.assertEqual(Path(measured["inputs"]["saves"]), (out / "saves").resolve())
            self.assertEqual((out / "saves" / "stock-bespin.eawr-ckp").read_bytes(), b"save")
            self.assertEqual(run["benchmark"]["from_save"], tick)
            self.assertEqual(run["benchmark"]["save_key"], recipe["key"])

            # Another build misses the cache and makes its save on the rig first.
            artifact.write_text(json.dumps(dict(sha256="e" * 64)))
            bench.write_spec(spec, ["stock-bespin"], "free", preparations=preparations)
            calls = []

            def saving_rig(_args, save_spec, output):
                calls.append(json.loads(Path(save_spec).read_text())["runs"][0]["name"])
                directory = output / "run1"
                directory.mkdir(parents=True)
                (directory / "stock-bespin.eawr-ckp").write_bytes(b"fresh")
                return 0, directory
            bench.invoke_rig = saving_rig
            try:
                self.assertEqual(bench.prepare_saves(args, ["stock-bespin"], preparations, spec, out), 0)
            finally:
                bench.invoke_rig = original
            self.assertEqual(calls, ["stock-bespin"])
            self.assertEqual((out / "saves" / "stock-bespin.eawr-ckp").read_bytes(), b"fresh")
            made = list((root / "cache").glob("*/recipe.json"))
            self.assertEqual(len(made), 1, "only the new build's recipe is written")
            self.assertEqual(json.loads(made[0].read_text())["viewer_sha256"], "e" * 64)

    def test_a_loaded_run_keeps_the_full_runs_window(self):
        # Saved at 560: the first loaded frame (561) already has projectiles. A full run's contact rule
        # would start the window at 621; a loaded run keeps the scene's window start.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "stock-bespin.csv").write_text("tick,wall_frame_ms,projectiles\n561,10,5\n600,10,5\n2300,10,5\n")
            for saved, low in ((None, 621), (560, 600)):
                benchmark = dict(window=[600, 2300]) if saved is None else dict(window=[600, 2300], from_save=saved)
                (root / "_spec.json").write_text(json.dumps(dict(runs=[dict(name="stock-bespin", benchmark=benchmark)])))
                row = bench.analyse_scene(root, "stock-bespin", bench.SCENES["stock-bespin"])
                self.assertEqual(row["first_projectile_tick"], 561)
                self.assertEqual(row["window_ticks"], [low, 2300])


    def test_heavy_save_scenes_carry_the_owner_setups_and_save_at_the_owner_ticks(self):
        # The setups come from the owner's saves (embedded replay SKSU record): map, seed 67, slots, AI levels, credits.
        anaxes, raw = bench.SCENES["heavy-anaxes"]["args"], bench.SCENES["raw-heavy-yavin"]["args"]
        self.assertEqual(anaxes[anaxes.index("--eawr-skirmish-seed") + 1], "67")
        self.assertEqual(anaxes[anaxes.index("--eawr-skirmish-credits") + 1], "10000")
        self.assertEqual(anaxes[anaxes.index("--eawr-map") + 1], "data/art/maps/anaxes sprawl.ted")
        self.assertEqual(anaxes[anaxes.index("--eawr-skirmish-players") + 1], "1,2,3")
        self.assertEqual([a for a in anaxes if a.endswith(":none")], ["1:none", "2:none", "3:none"])
        self.assertEqual([a for a in anaxes if a[:2] in ("1:", "2:", "3:") and not a.endswith(":none")],
                         ["1:Rebel:0:human", "2:Rebel:0:ai:normal", "3:Empire:1:ai:normal"])
        slots = [a for a in raw if a[:2] in tuple(f"{n}:" for n in range(1, 8)) and not a.endswith(":none")]
        self.assertEqual(len(slots), 7)
        self.assertTrue(all(s.endswith(":ai:hard") for s in slots[1:]))
        self.assertEqual(raw[raw.index("--eawr-skirmish-credits") + 1], "16000")
        self.assertEqual(bench.from_save_tick("heavy-anaxes", None), 20310)
        self.assertEqual(bench.from_save_tick("heavy-anaxes-ai", None), 20310)
        self.assertEqual(bench.from_save_tick("raw-heavy-yavin", None), 19700)
        self.assertEqual(bench.select("heavy-save"), ["heavy-anaxes", "heavy-anaxes-ai", "raw-heavy-yavin"])


    def test_heavy_save_describe_reads_a_committed_battle_save(self):
        spec = importlib.util.spec_from_file_location("heavy_save", ROOT / "tools/performance/heavy_save.py")
        heavy = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(heavy)
        described = heavy.describe(ROOT / "tests/skirmish/fixtures/saves/tactical-v2-host.eawr-ckp")
        self.assertEqual((described["tick"], described["players"], described["setup_units"], described["commands"]), (7, 3, 9, 10))
        self.assertEqual(heavy.SAVE_TICKS, {"heavy-anaxes": 20310, "heavy-anaxes-ai": 20310, "raw-heavy-yavin": 19700})
        for scene in heavy.SAVE_TICKS:
            self.assertEqual(bench.from_save_tick(scene, None), heavy.SAVE_TICKS[scene])


def pe_file(rows=None, linker=(14, 44)):
    """The start of an .exe; `rows` = (product id, build, objects) of its Rich header, None for no header (lld-link)."""
    rich = b""
    if rows is not None:
        key = 0x5AC31F07
        words = [0x536E6144, 0, 0, 0]
        for product, build, count in rows:
            words += [product << 16 | build, count]
        rich = b"".join(struct.pack("<I", word ^ key) for word in words) + b"Rich" + struct.pack("<I", key) + bytes(8)
    offset = 0x80 + len(rich)
    dos = b"MZ" + bytes(0x3A) + struct.pack("<I", offset) + bytes(0x40)
    return dos + rich + b"PE\0\0" + bytes(20) + b"\x0b\x02" + bytes(linker) + bytes(64)


def msvc_file(build=35211, *more):
    # The static C runtime's objects come from another build of the same toolset; imports carry product 1.
    return pe_file([(0x0105, 35207, 140), (0x0001, 0, 101), (0x0105, build, 60), (0x0102, build, 1), *more])


def elf_file(*comments):
    names = b"\0.comment\0.shstrtab\0"
    comment = b"\0".join(text.encode() for text in comments) + b"\0"
    header = b"\x7fELF\x02\x01\x01" + bytes(9) + struct.pack("<HHIQQQIHHHHHH", 2, 62, 1, 0, 0, 64 + len(names) + len(comment),
                                                              0, 64, 0, 0, 64, 3, 2)
    sections = bytes(64)
    for name, offset, size in ((1, 64 + len(names), len(comment)), (10, 64, len(names))):
        sections += struct.pack("<IIQQQQIIQQ", name, 1, 0, 0, offset, size, 0, 0, 1, 0)
    return header + names + comment + sections


GCC = "GCC: (Ubuntu 14.2.0-4ubuntu2~24.04) 14.2.0"
CLANG = "Ubuntu clang version 18.1.3 (1ubuntu1)"


class BuildToolsetTests(unittest.TestCase):
    """#3681: a matched-pair timing names the compiler of both binaries."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def write(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data if isinstance(data, bytes) else json.dumps(data).encode())
        return path

    def test_the_marks_in_a_binary_name_its_compiler(self):
        for data, expected in ((msvc_file(), "MSVC 14.44.35211"), (elf_file(GCC), "GNU 14.2.0"),
                               (elf_file(GCC, CLANG), "Clang 18.1.3")):
            toolset = build_toolset.read(self.write("binary", data))
            self.assertEqual(build_toolset.label(toolset), expected)
            self.assertEqual((toolset["source"], toolset["sha256"]), ("binary", hashlib.sha256(data).hexdigest()))

    def test_a_binary_that_does_not_prove_its_compiler_is_unknown(self):
        cases = {"no mark": pe_file(), "clang-cl objects beside the C runtime": msvc_file(35211, (0, 0, 400)),
                 "only the C runtime is MSVC": pe_file([(0x0105, 35207, 140), (0x0102, 35211, 1)]),
                 "two compilers": elf_file(GCC, GCC.replace("14.2.0", "13.3.0")), "no comment": elf_file(),
                 "truncated": msvc_file()[:0x90], "stub": b"MZ", "text": b"hello", "empty": b""}
        for name, data in cases.items():
            with self.subTest(name):
                toolset = build_toolset.read(self.write("binary", data))
                self.assertEqual(build_toolset.label(toolset), "unknown")
                self.assertTrue(toolset["reason"])

    def test_the_builds_record_names_a_compiler_the_binary_does_not(self):
        data = pe_file()
        exe = self.write("sim/sim_headless.exe", data)
        record = dict(schemaVersion=1, preset="windows-clang-ninja", sha256=hashlib.sha256(data).hexdigest(),
                      toolset={"name": "Clang", "version": "20.1.2"})
        provenance = self.write("sim/provenance.json", record)
        for path in (exe, provenance):
            toolset = build_toolset.read(path)
            self.assertEqual((build_toolset.label(toolset), toolset["source"]), ("Clang 20.1.2", "build record"))
        # A record from before the field, and one of another file, leave it unknown.
        self.write("sim/provenance.json", {k: v for k, v in record.items() if k != "toolset"})
        self.assertEqual(build_toolset.label(build_toolset.read(exe)), "unknown")
        self.write("sim/provenance.json", dict(record, sha256="0" * 64))
        toolset = build_toolset.read(exe)
        self.assertEqual(build_toolset.label(toolset), "unknown")
        self.assertIn("another file", toolset["reason"])

    def test_an_msvc_preset_in_the_record_explains_unmarked_objects(self):
        data = msvc_file(35211, (0, 0, 3))
        exe = self.write("sim_headless.exe", data)
        self.write("provenance.json", dict(preset="windows-msvc-ninja", sha256=hashlib.sha256(data).hexdigest()))
        self.assertEqual(build_toolset.label(build_toolset.read(exe)), "MSVC 14.44.35211")

    def test_the_build_tree_names_the_compiler_in_the_toolsets_form(self):
        self.write("tree/CMakeCache.txt", b"")
        cmake = self.write("tree/CMakeFiles/3.31.0/CMakeCXXCompiler.cmake",
                           b'set(CMAKE_CXX_COMPILER_ID "MSVC")\nset(CMAKE_CXX_COMPILER_VERSION "19.44.35211.0")\n')
        exe = self.write("tree/apps/sim_bench.exe", pe_file())
        os.utime(cmake, (1000, 1000))
        toolset = build_toolset.read(exe)
        self.assertEqual((build_toolset.label(toolset), toolset["source"]), ("MSVC 14.44.35211", "build tree"))
        os.utime(exe, (500, 500))  # built before the tree was set up with this compiler
        self.assertEqual(build_toolset.label(build_toolset.read(exe)), "unknown")

    def test_a_pair_says_same_different_or_unknown(self):
        old, new = msvc_file(35207), msvc_file(35211)
        read = {name: build_toolset.read(self.write(name, data)) for name, data in
                (("old", old), ("new", new), ("none", pe_file()))}
        same = build_toolset.compare(read["new"], read["new"])
        self.assertEqual(same["verdict"], "same")
        different = build_toolset.compare(read["old"], read["new"])
        self.assertEqual(different["verdict"], "different")
        self.assertIn("TOOLSETS DIFFER (before MSVC 14.44.35207, after MSVC 14.44.35211)", different["note"])
        self.assertEqual(different["before"]["sha256"], hashlib.sha256(old).hexdigest())
        for before, after, side in (("none", "new", "before"), ("new", "none", "after"), ("none", "none", "before and after")):
            block = build_toolset.compare(read[before], read[after])
            self.assertEqual(block["verdict"], "unknown")  # two unknown compilers are not the same compiler
            self.assertIn(f"TOOLSET UNKNOWN for {side} ", block["note"])

    def test_pair_command_writes_the_receipt_and_old_receipts_read_as_unknown(self):
        receipt = self.write("receipt.json", {"rows": [1, 2]})
        self.assertEqual(build_toolset.receipt_toolsets(json.loads(receipt.read_text()))["verdict"], "unknown")
        for old in ([], None, {"toolsets": None}, {"toolsets": {}}):
            self.assertEqual(build_toolset.receipt_toolsets(old)["verdict"], "unknown")
        before, after = self.write("before", elf_file(GCC)), self.write("after", elf_file(GCC, CLANG))
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as errors:
            code = build_toolset.main(["pair", "--before", str(before), "--after", str(after), "--receipt", str(receipt)])
        self.assertEqual(code, 0)
        self.assertIn("TOOLSETS DIFFER", errors.getvalue())
        written = json.loads(receipt.read_text())
        self.assertEqual(written["rows"], [1, 2])
        self.assertEqual(build_toolset.receipt_toolsets(written), written["toolsets"])
        self.assertEqual([build_toolset.label(written["toolsets"][k]) for k in ("before", "after")], ["GNU 14.2.0", "Clang 18.1.3"])

    def bench_run(self, name, manifest):
        directory = self.root / name
        self.write(f"{name}/_spec.json", {"runs": [{"name": "stock-menu"}]})
        path = self.write(f"{name}-artifact.json", manifest)
        self.write(f"{name}/viewer-artifact-source.json", dict(manifest=str(path), commit="a" * 40, sha256=manifest["sha256"]))
        with contextlib.redirect_stdout(io.StringIO()):
            bench.analyse(directory, {"id": name})
        return directory / "results.json", path

    def test_bench_results_name_the_viewers_compiler(self):
        recorded = {"sha256": "1" * 64, "dllSha256": "1" * 64, "toolset": {"name": "Clang", "version": "20.1.2"}}
        results, manifest = self.bench_run("after", recorded)
        self.assertEqual(json.loads(results.read_text())["meta"]["viewer_toolset"]["version"], "20.1.2")
        self.assertIn("(compiler Clang 20.1.2)", results.with_name("results.md").read_text())
        manifest.unlink()  # analysed again after the build's folder is gone
        with contextlib.redirect_stdout(io.StringIO()):
            bench.analyse(results.parent, {})
        self.assertEqual(build_toolset.label(build_toolset.read(results)), "Clang 20.1.2")
        # A manifest without the field: the DLL in its zip answers for an MSVC build.
        dll = msvc_file()
        archive = self.root / "viewer.zip"
        with zipfile.ZipFile(archive, "w") as zipped:
            zipped.writestr("bin/" + build_toolset.VIEWER_DLL, dll)
        before, _ = self.bench_run("before", {"sha256": hashlib.sha256(dll).hexdigest(), "localZip": str(archive)})
        block = build_toolset.compare(build_toolset.read(before), build_toolset.read(results))
        self.assertIn("before MSVC 14.44.35211, after Clang 20.1.2", block["note"])
        old, _ = self.bench_run("old", {"sha256": "2" * 64})
        self.assertIn("(compiler unknown)", old.with_name("results.md").read_text())
        document = json.loads(old.read_text())
        del document["meta"]["viewer_toolset"]
        self.assertEqual(build_toolset.label(build_toolset.read(self.write("results.json", document))), "unknown")

    def test_the_base_and_head_viewer_suite_keeps_both_compilers_with_its_timings(self):
        # The suite's galaxy generator is not needed for the receipt (and is not in the tree).
        stubs = {name: types.ModuleType(name) for name in ("gc_scale_probe_gen", "gc_scale_probe_gpu")}
        spec = importlib.util.spec_from_file_location("hud_facts_suite", ROOT / "tools/performance/gc_render_hud_facts_suite.py")
        suite = importlib.util.module_from_spec(spec)
        with mock.patch.dict(sys.modules, stubs):
            spec.loader.exec_module(suite)
        head = pe_file()
        case = suite.HudFactsPair("test_cost")
        case.directory, case.mod = self.root, None
        case.libraries = {"base": self.write("base.dll", msvc_file()), "head": self.write("head.dll", head)}
        record = self.write("head.json", {"dllSha256": hashlib.sha256(head).hexdigest(), "toolset": {"name": "Clang", "version": "20.1.2"}})

        def measure(label, campaign, mod, reveal, ai, repeat):
            return {"label": label, "campaign": campaign, "reveal": reveal, "ai": ai, "repeat": repeat,
                    "frame_ms": {"avg": 1.0, "p50": 1.0}, "hud_work": {}, "session": {"session_tick": 1},
                    "phases": {name: {"avg_ms": 1.0, "calls": 1, "total_ms": 1.0} for name in ("hud_facts", "hud_commands")}}

        for records, verdict in (({"base": None, "head": str(record)}, "different"), ({"base": None, "head": None}, "unknown")):
            with mock.patch.multiple(suite, RECORDS=records, HEAD_ONLY=False), mock.patch.object(case, "measure", measure), \
                    contextlib.redirect_stdout(io.StringIO()) as output:
                case.test_cost()
            toolsets = json.loads((self.root / "cost-toolsets.json").read_text())
            self.assertEqual((toolsets["verdict"], build_toolset.label(toolsets["before"])), (verdict, "MSVC 14.44.35211"))
            for line in json.loads((self.root / "cost-summary.json").read_text()):
                self.assertEqual(line["toolsets"], toolsets)
            self.assertIn(toolsets["note"], output.getvalue())


if __name__ == "__main__":
    unittest.main()
