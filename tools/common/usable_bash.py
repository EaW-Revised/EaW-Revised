"""A usable bash for tests and tools: on Windows Git's bin/bash.exe, never the WSL launcher stub.

`shutil.which("bash")` on a Windows host can return <SystemRoot>/System32/bash.exe (or a WindowsApps alias), the WSL launcher:
it exits non-zero or prints launcher text when no distribution is installed. Hosts differ (some have no bash on PATH at all),
so callers use this and keep their skip-if-no-bash behaviour. It never changes PATH.
"""
import os
import pathlib
import shutil
import subprocess

import hidden_console
hidden_console.install()


def _norm(path):
    return os.path.abspath(str(path)).replace("\\", "/").lower()


def is_wsl_stub(path):
    """True for the WSL launcher: anything under <SystemRoot>/System32|Sysnative|SysWOW64, or a WindowsApps alias."""
    low = _norm(path)
    sysroot = _norm(os.environ.get("SystemRoot", "C:/Windows")).rstrip("/")
    for sub in ("system32", "sysnative", "syswow64"):
        if low.startswith(sysroot + "/" + sub + "/"):
            return True
    return "/windowsapps/" in low


def _git_roots():
    roots = []
    git = shutil.which("git")
    if git:
        roots.append(pathlib.Path(git).resolve().parent.parent)  # <root>/cmd/git.exe or <root>/bin/git.exe
        try:
            out = subprocess.run([git, "--exec-path"], capture_output=True, text=True, timeout=20).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            out = ""
        if out:
            p = pathlib.Path(out)
            for parent in [p, *p.parents]:  # <root>/mingw64/libexec/git-core
                if parent.name.lower() in ("mingw64", "mingw32", "clangarm64", "usr"):
                    roots.append(parent.parent)
                    break
    for var in ("ProgramFiles", "ProgramW6432", "ProgramFiles(x86)"):
        if os.environ.get(var):
            roots.append(pathlib.Path(os.environ[var]) / "Git")
    return roots


def usable_bash():
    """Path of a usable bash (str), or None. Linux: shutil.which('bash'). Windows: Git's bash, never the WSL stub."""
    if os.name != "nt":
        return shutil.which("bash")
    for root in _git_roots():
        for rel in ("bin/bash.exe", "usr/bin/bash.exe"):
            candidate = root / rel
            if candidate.is_file() and not is_wsl_stub(candidate):
                return str(candidate)
    found = shutil.which("bash")  # an MSYS/Cygwin bash elsewhere on PATH, but never the launcher stub
    if found and not is_wsl_stub(found):
        return found
    return None
