"""Shared live pad checks for the two stock construction dust captures."""


def run_pad_case(test, directory, name, args, *, map_name, session, camera=None, capture=False):
    case = test._rig_case(directory, name, (
        "--eawr-lighting", "sh", "--eawr-environment", "map", "--eawr-shadows", "on",
        "--eawr-audio", "off", *args), session=session, camera=camera, map_name=map_name)
    if not capture:
        index = case["args"].index("--eawr-capture")
        del case["args"][index:index + 2]
    code, report = test._run_case(directory, name, case, engine_args=("--render-thread", "separate"))
    test.assertEqual(code, 0, report.get("failure"))
    if capture:
        test.assertGreater((directory / f"{name}.png").stat().st_size, 0)
    return report


def assert_construction_dust(test, report, entity, tick, proxy):
    live = report["live_session"]
    test.assertEqual(live["presented_tick"], tick)
    test.assertEqual(live["rejected"], [])
    test.assertTrue(live["headless_hashes_equal"])
    pad = next(row for row in live["pads"] if row["entity"] == entity)
    test.assertEqual(pad["owner"], 1, pad)
    test.assertEqual(pad["constructed"], 0, pad)
    child = pad["under_construction"]
    test.assertGreater(child, 0, pad)
    test.assertNotEqual(child, entity, pad)
    test.assertTrue(0 < pad["build_progress"] < 1, pad)

    effects = report["unit_emitters"]
    active = effects["emitting_by_unit"].get(str(child), {})
    starts = [row for row in effects["start_log"] if row["unit"] == child and row["proxy"] == proxy]
    detail = {"pad": pad, "proxy": proxy, "active": active, "starts": starts,
              "start_log_full": effects["start_log_full"], "not_admitted": effects["not_admitted"],
              "start_failed": effects["start_failed"]}
    test.assertGreater(active.get(proxy, 0), 0, detail)
    test.assertTrue(any(row["max_visible_quads"] > 0 for row in starts), detail)
