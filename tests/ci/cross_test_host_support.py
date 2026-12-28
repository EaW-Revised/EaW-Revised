"""Shared fixtures for the tests that run cross_test_host."""

import subprocess
import types


def start_via_run(command, env, cwd, stdout):
    """cross_test_host.start_tree for tests that fake subprocess.run: the (faked) call runs at once and the tree is a finished one."""
    kwargs = {'env': env, 'stdout': stdout, 'stderr': subprocess.STDOUT}
    if cwd is not None:
        kwargs['cwd'] = cwd
    code = subprocess.run(command, **kwargs).returncode
    done = types.SimpleNamespace(poll=lambda: code, wait=lambda: code, pid=0)
    return types.SimpleNamespace(popen=done, cpu_seconds=lambda: None, pids=lambda: [], kill=lambda: None, close=lambda: None)
