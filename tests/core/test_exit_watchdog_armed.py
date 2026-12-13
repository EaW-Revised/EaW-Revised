"""#10067: the viewer's quit is bounded (source contracts).

The viewer cannot run without a GPU here, so the wiring is checked in the source: the countdown is armed when the host
leaves the tree (every quit path passes it, engine-driven ones included), stop() records the exit code the watchdog
ends the process with, the expiry action writes the dump and ends the process, and the mounted-mods shutdown prints
its steps so a stalled quit shows where it stops.
"""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "apps/viewer/src"


def text(name: str) -> str:
    return (SRC / name).read_text(encoding="utf-8")


class ExitWatchdogWiringTests(unittest.TestCase):
    def test_exit_tree_arms_the_watchdog_first(self):
        setup = text("viewer_host_camera_setup.cpp")
        start = setup.index("case NOTIFICATION_EXIT_TREE:")
        end = setup.index("case NOTIFICATION_PREDELETE:")
        branch = setup[start:end]
        self.assertIn("start_exit_watchdog();", branch)
        # Armed before anything in the branch that could itself stall (the report write, the window memory save).
        self.assertLess(branch.index("start_exit_watchdog();"), branch.index("front_end_->close()"))

    def test_each_decided_quit_arms_before_it_tears_down(self):
        front_end = text("front_end_mode.cpp")
        quit_step = front_end[front_end.index("if (result == model::Step::quit) {"):]
        self.assertLess(quit_step.index("start_exit_watchdog();"), quit_step.index('stop_attract("exit");'))
        setup = text("viewer_host_camera_setup.cpp")
        close = setup[setup.index("case NOTIFICATION_WM_CLOSE_REQUEST:"):]
        self.assertLess(close.index("start_exit_watchdog();"), close.index("close_active_modes"))
        host = text("viewer_host.cpp")
        stop = host[host.index("void ViewerHost::stop("):]
        self.assertLess(stop.index("exit_watchdog_exit_code() = result;"), stop.index("start_exit_watchdog();"))

    def test_the_waits_on_the_quit_path_are_named_first(self):
        assets = text("map_mode_assets.cpp")
        self.assertLess(assets.index("joining the particle lane"), assets.index("particle_lane->shutdown();"))
        self.assertLess(assets.index("waiting for the unfinished map load"), assets.index("ready_load.reset();"))

    def test_a_quit_leaves_an_unfinished_load_alive_and_ends_before_unload(self):
        mode = text("map_mode.cpp")
        destructor = mode[mode.index("MapMode::~MapMode() {"):]
        destructor = destructor[:destructor.index("\n}")]
        # core_load_quit_contracts tests what the helper does; here, that the mode asks it about the whole load.
        self.assertIn("leave_unfinished_load(state_, quit_decided().load()", destructor)
        self.assertIn("state.particle_lane->shutdown();", destructor)
        helper = text("load_quit.hpp")
        self.assertIn("if (!state || !quitting || !state->ready_load) return false;", helper)
        # A match is cancelled only after its session stopped, a start finish_start has not taken over included.
        self.assertLess(helper.index("state->live_session->stop_for_quit();"), helper.index("state->options.lan->cancel();"))
        view = text("live_session_prepare.cpp")
        stop = view[view.index("void LiveSessionView::stop_for_quit() {"):]
        stop = stop[:stop.index("\n}")]
        self.assertLess(stop.index("stop_pending_start(start_future_, start_result_);"), stop.index("finish();"))
        types = text("register_types.cpp")
        shutdown = types[types.index("void uninitialize_eawr_viewer("):]
        self.assertLess(shutdown.index("AbandonedWork::any()"), shutdown.index("uninstall_crash_handler()"))
        self.assertIn("end_process_now(", shutdown)
        for step, call in (("flushing the model cache", "shutdown_model_facts_cache()"),
                           ("closing the GPU memory journal", "shutdown_journal()"),
                           ("stopping the LAN drains", "shutdown_lan_drains()")):
            self.assertLess(shutdown.index(step), shutdown.index(call))

    def test_stop_records_the_exit_code(self):
        host = text("viewer_host.cpp")
        body = host[host.index("void ViewerHost::stop("):]
        self.assertIn("exit_watchdog_exit_code() = result;", body)

    def test_expiry_ends_the_process_with_that_code(self):
        header = text("viewer_exit_watchdog.hpp")
        self.assertIn("core::ExitWatchdog::arm(", header)
        self.assertIn("end_hung_exit(exit_watchdog_exit_code().load(), shutdown_trace::last_step())", header)
        self.assertIn("end_process_now(exit_watchdog_exit_code().load())", header)  # the report itself stalls
        handler = text("crash_handler.cpp")
        self.assertEqual(handler.count("void end_hung_exit("), 2)  # Windows and the other platforms
        self.assertIn("TerminateProcess(GetCurrentProcess()", handler)
        self.assertIn("save_exit_hang(last_step)", handler[handler.index("void end_hung_exit("):])
        self.assertIn("GetThreadWaitChain(", handler)

    def test_mounted_mods_shutdown_prints_its_steps(self):
        mods = text("viewer_mounted_mods.hpp")
        body = mods[mods.index("inline void shutdown_mounted_mods()"):]
        for step in ("joining the discovery thread", "stopping the digest jobs", "mounted mods: stopped"):
            self.assertIn(step, body)
        # The quit does not join unfinished mod work: it waits a bounded time, then leaves it running.
        body = body[:body.index("mounted mods: stopped")]
        self.assertLess(body.index("worker.join();"), body.index("worker.detach();"))
        self.assertLess(body.index("while (!discovered()"), body.index("worker.join();"))
        self.assertLess(body.index("digests->cancel_and_wait(mounted_mods_quit_wait)"),
                        body.index("AbandonedWork::keep(std::move(digests))"))
        self.assertLess(body.index("AbandonedWork::keep(std::move(digests))"), body.index("digests.reset();"))


if __name__ == "__main__":
    unittest.main()
