import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

# kGodotExecutableName in apps/launcher/src/launcher_flow.hpp: the kit's engine on each POSIX platform.
ENGINE_NAME = "godot.macos.editor.universal" if sys.platform == "darwin" else "godot.linuxbsd.editor.x86_64"

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    package = root / "package"
    package.mkdir()
    binary = package / "eawr"
    shutil.copy2(sys.argv[1], binary)
    (package / "launcher").mkdir()
    (package / "launcher" / "project.godot").write_text("config_version=5\n")
    godot = package / ENGINE_NAME
    godot.write_text("#!/bin/sh\nexit 0\n")
    godot.chmod(0o755)
    home = root / "home"
    home.mkdir()
    env = os.environ.copy()
    env.update({name: str(home) for name in ("HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "APPDATA")})
    result = subprocess.run([binary, "--mods", "--instance", "auto", "--eawr-self-check"], env=env, capture_output=True, timeout=30)
    assert result.returncode == 0, (result.returncode, result.stderr)
    assert not list(home.iterdir()), list(home.rglob("*"))
