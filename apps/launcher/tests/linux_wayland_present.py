"""The Linux launcher turns Mesa's Wayland commit timing off for the game under Wayland, and only there.

The built eawr runs against a fake engine that records MESA_VK_WSI_DEBUG; the player's own value (an empty one included)
always reaches the game unchanged. See apps/launcher/README.md, "Wayland".
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

UNSET = object()


def run(binary: Path, root: Path, name: str, wayland, mesa) -> tuple[str | None, str]:
    package = root / name / "package"
    (package / "godot").mkdir(parents=True)
    (package / "project").mkdir()
    (package / "project" / "project.godot").write_text("config_version=5\n")
    shutil.copy2(binary, package / "eawr")
    seen = root / name / "seen"
    engine = package / "godot" / "godot.linuxbsd.editor.x86_64"
    engine.write_text("#!/bin/sh\n"
                      f"if [ \"${{MESA_VK_WSI_DEBUG+set}}\" = set ]; then printf 'set:%s' \"$MESA_VK_WSI_DEBUG\" > '{seen}';\n"
                      f"else printf unset > '{seen}'; fi\n")
    engine.chmod(0o755)
    game = root / name / "Star Wars Empire at War"
    (game / "GameData" / "Data").mkdir(parents=True)
    (game / "corruption" / "Data").mkdir(parents=True)
    (game / "corruption" / "StarWarsG.exe").write_bytes(b"MZ")
    home = root / name / "home"
    home.mkdir()
    user = root / name / "user"
    env = {key: value for key, value in os.environ.items() if key not in ("WAYLAND_DISPLAY", "MESA_VK_WSI_DEBUG")}
    env.update({key: str(home) for key in ("HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME")})
    if wayland is not UNSET:
        env["WAYLAND_DISPLAY"] = wayland
    if mesa is not UNSET:
        env["MESA_VK_WSI_DEBUG"] = mesa
    result = subprocess.run([package / "eawr", "--no-dialogs", "--game-root", str(game), "--user-data", str(user)],
                            env=env, capture_output=True, timeout=60)
    assert result.returncode == 0, (name, result.returncode, result.stderr)
    text = seen.read_text()
    log = (user / "launcher" / "launcher.log").read_text(errors="replace")
    return (None if text == "unset" else text.removeprefix("set:")), log


def main() -> int:
    binary = Path(sys.argv[1])
    failures = []
    cases = [
        # name, WAYLAND_DISPLAY, MESA_VK_WSI_DEBUG, what the game sees, whether the launcher logs the switch
        ("wayland", "wayland-0", UNSET, "nowlts", True),
        ("x11", UNSET, UNSET, None, False),
        ("empty-display", "", UNSET, None, False),
        ("player-value", "wayland-0", "noshm", "noshm", False),
        ("player-empty", "wayland-0", "", "", False),
    ]
    with tempfile.TemporaryDirectory() as temp:
        for name, wayland, mesa, expected, logged in cases:
            seen, log = run(binary, Path(temp), name, wayland, mesa)
            if seen != expected:
                failures.append(f"{name}: the game saw MESA_VK_WSI_DEBUG={seen!r}, expected {expected!r}")
            if ("Wayland: MESA_VK_WSI_DEBUG=nowlts" in log) != logged:
                failures.append(f"{name}: launcher.log {'lacks' if logged else 'has'} the Wayland line")
    for failure in failures:
        print(failure, file=sys.stderr)
    if not failures:
        print("linux wayland present: ok")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
