"""Installed-mod sweep: loadcheck, galactic campaign start and a short space battle for every installed mod chain.

Usage and outputs: tools/validation/mod_sweep.md. Two halves in one file:

  * `host-inventory` and `host-chain` run ON the machine that holds the game and the mods. They start only our own
    executables, read mod folders and write only under their own work folder.
  * `run` is the controller: it copies the build and this file to a pool host over SSH (or runs here with --local),
    goes chain by chain, fetches each result and rewrites summary.json / summary.md. A chain that already has a
    result for the same builds is skipped, so the same command resumes an interrupted sweep.
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
STEPS = ("loadcheck", "campaign", "battle")
PROGRAMS = ("sim_headless.exe", "eawr_loadcheck.exe")
SERVICE = "eawr_mods_service.exe"
KNOWN_CHAINS = ROOT / "tests" / "scene" / "shader_census_known_chains.json"
CAMPAIGN_TICKS = 30
BATTLE_TICKS = 5400  # three minutes of game time at 30 ticks a second
# Generous: a cold first read of a large mod on a laptop disk takes many minutes.
STEP_TIMEOUT = {"loadcheck": 1800, "campaign": 1200, "battle": 1200}
LOG_LIMIT = 2 * 1024 * 1024
WARNING_GROWTH = 0.20
TIME_GROWTH = 0.30
TIME_FLOOR_S = 2.0  # a load that got slower by less than this is timer noise, whatever the ratio
DIAGNOSTIC = re.compile(r"EAWR-[A-Z]+(?:-[A-Z]+)*-\d{4}")
ERROR_LINE = re.compile(r"(^\[FAIL\]|^error:|^fatal|EAWR-CRASH|\berror EAWR-|\[error\]|: error\b)", re.IGNORECASE)
WARNING_LINE = re.compile(r"(^warning:|\bwarning\b)", re.IGNORECASE)


# ---------------------------------------------------------------- parsing and comparison (no game needed)

def first_error(text: str) -> str:
    """The first line of a step's output that names a failure, else its last non-empty line."""
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    for line in lines:
        if ERROR_LINE.search(line):
            return line[:400]
    return lines[-1][:400] if lines else ""


def count_warnings(text: str) -> int:
    return sum(1 for line in text.splitlines() if WARNING_LINE.search(line))


def parse_loadcheck(report: dict | None) -> dict:
    """pass/fail, first error and warning count of an eawr_loadcheck report."""
    if not report:
        return {"ok": False, "error": "no load check report", "warnings": None, "errors": []}
    errors, rows = [], report.get("diagnostics") or []
    for row in rows:
        if str(row.get("severity", "")).lower() == "error":
            errors.append(diagnostic_text(row))
    ok = bool(report.get("ok"))
    error = "" if ok else (errors[0] if errors else f"load check stopped at stage {report.get('stage')}")
    return {"ok": ok, "error": error, "warnings": report.get("warning_count"), "errors": errors[:50]}


def diagnostic_text(row: dict) -> str:
    message = row.get("message") or next(iter(row.get("messages") or row.get("examples") or []), "")
    return f"{row.get('code', '')}: {message}".strip(": ")[:400]


def hostable_campaigns(report: dict | None) -> list[str]:
    """Campaign names from the `lobby_hostable` fact ("name:planets;name:planets;")."""
    text = ((report or {}).get("facts") or {}).get("lobby_hostable") or ""
    return [entry.rsplit(":", 1)[0] for entry in text.split(";") if ":" in entry]


def compare_chain(before: dict, after: dict) -> list[dict]:
    """What got worse from `before` to `after`: pass->fail, new errors, warnings +20 %, load time +30 %."""
    flags = []
    for step in STEPS:
        old, new = (before.get("steps") or {}).get(step), (after.get("steps") or {}).get(step)
        if not old or not new or new.get("skipped") or old.get("skipped"):
            continue

        def flag(kind, was, now, detail=""):
            flags.append({"step": step, "kind": kind, "before": was, "after": now, "detail": detail})

        if old.get("ok") and not new.get("ok"):
            flag("pass->fail", "pass", "fail", new.get("error", ""))
        elif not old.get("ok") and not new.get("ok") and signature(old.get("error")) != signature(new.get("error")):
            flag("different failure", old.get("error", ""), new.get("error", ""), new.get("error", ""))
        added = sorted({signature(e) for e in new.get("errors") or []} - {signature(e) for e in old.get("errors") or []})
        if added and not (old.get("ok") and not new.get("ok")):
            flag("new errors", len(old.get("errors") or []), len(new.get("errors") or []), added[0])
        was, now = old.get("warnings"), new.get("warnings")
        if was is not None and now is not None and now > was and now - was > was * WARNING_GROWTH:
            flag("warnings +>20%", was, now)
        was, now = old.get("seconds"), new.get("seconds")
        if old.get("ok") and new.get("ok") and was and now and now - was > max(was * TIME_GROWTH, TIME_FLOOR_S):
            flag("load time +>30%", was, now)
    return flags


def signature(error: str | None) -> str:
    """An error without the parts that differ between two runs of one failure: paths and numbers (codes keep theirs)."""
    text = re.sub(r"[A-Za-z]:[\\/][^\s'\"]+", "<path>", error or "")
    return re.sub(r"(?<![-A-Za-z0-9])\d+", "#", text)


def build_summary(results: list[dict], labels: list[str], planned: int, meta: dict) -> dict:
    """`labels[0]` is the build under test; `labels[1]`, when present, is the build it is compared with."""
    rows = []
    for result in sorted(results, key=lambda r: r["id"]):
        builds = result.get("builds") or {}
        flags = compare_chain(builds[labels[1]], builds[labels[0]]) if len(labels) > 1 and all(
            label in builds for label in labels[:2]) else []
        rows.append({"id": result["id"], "name": result.get("name", ""), "layers": result.get("layers", []),
                     "skipped": result.get("skipped", ""), "builds": builds, "flags": flags,
                     "inputs_changed": result.get("inputs_changed") or []})
    done = [row for row in rows if not row["skipped"]]
    return {**meta, "planned": planned, "finished": len(rows), "labels": labels, "chains": rows,
            "worse": [row["id"] for row in rows if row["flags"]],
            "failing": [row["id"] for row in done if any(
                not step.get("ok") and not step.get("skipped")
                for step in ((row["builds"].get(labels[0]) or {}).get("steps") or {}).values())]}


def cell(text) -> str:
    return str(text).replace("|", "\\|").replace("\n", " ")


def summary_markdown(summary: dict) -> str:
    labels = summary["labels"]
    lines = [f"# Installed-mod sweep {summary.get('date', '')}", "",
             f"Host {summary.get('host', 'local')}; chains finished {summary['finished']} of {summary['planned']}; "
             f"builds: " + ", ".join(f"{k} `{v[:12]}`" for k, v in (summary.get('commits') or {}).items()), ""]
    lines += ["## Got worse" if len(labels) > 1 else "## Got worse (no comparison build)", ""]
    worse = [row for row in summary["chains"] if row["flags"]]
    if worse:
        lines += ["| chain | step | what | before | after | first error |", "|---|---|---|---|---|---|"]
        lines += [f"| {cell(row['id'] + ' ' + row['name'])} | {f['step']} | {f['kind']} | {cell(f['before'])} "
                  f"| {cell(f['after'])} | {cell(f['detail'])} |" for row in worse for f in row["flags"]]
    else:
        lines.append("Nothing.")
    lines += ["", f"## All chains ({labels[0]})", "",
              "| chain | layers | loadcheck | campaign | battle | warnings | load s | first error |",
              "|---|---|---|---|---|---|---|---|"]
    for row in summary["chains"]:
        name = cell(row["id"] + " " + row["name"])
        if row["skipped"]:
            lines.append(f"| {name} |  | skipped | | | | | {cell(row['skipped'])} |")
            continue
        steps = (row["builds"].get(labels[0]) or {}).get("steps") or {}
        states = []
        for step in STEPS:
            value = steps.get(step) or {}
            states.append("-" if not value or value.get("skipped") else "pass" if value.get("ok") else "FAIL")
        error = next((f"{s}: {steps[s]['error']}" for s in STEPS
                      if steps.get(s) and not steps[s].get("ok") and steps[s].get("error")), "")
        load = steps.get("loadcheck") or {}
        lines.append(f"| {name} | {len(row['layers'])} | {' | '.join(states)} | {load.get('warnings', '')} "
                     f"| {load.get('seconds', '')} | {cell(error)} |")
    touched = [row for row in summary["chains"] if row.get("inputs_changed")]
    lines += ["", "## Game and mod folders unchanged by the run", ""]
    lines += [f"- {cell(row['id'])}: CHANGED, e.g. {cell(row['inputs_changed'][0])}" for row in touched] or [
        "Yes, every chain."]
    return "\n".join(lines) + "\n"


# ---------------------------------------------------------------- host side

def write_json(path: pathlib.Path, value) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    pending = path.with_name(path.name + ".tmp")
    pending.write_text(json.dumps(value, indent=1), encoding="utf-8")
    os.replace(pending, path)


def read_json(path: pathlib.Path):
    try:
        return json.loads(path.read_text(encoding="utf-8-sig", errors="replace"))
    except (OSError, ValueError):
        return None


def service_call(program: pathlib.Path, user_data: pathlib.Path, requests: list[tuple[str, dict]]) -> list[dict]:
    """One eawr_mods_service session: hello, then each request in order; the results (paged methods joined)."""
    user_data.mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "APPDATA": str(user_data), "LOCALAPPDATA": str(user_data)}
    proc = subprocess.Popen([str(program)], cwd=str(user_data), env=env, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, encoding="utf-8")
    watchdog = threading.Timer(900, proc.kill)
    watchdog.start()
    counter = 0

    def call(method, params):
        nonlocal counter
        counter += 1
        proc.stdin.write(json.dumps({"id": counter, "method": method, "params": params}) + "\n")
        proc.stdin.flush()
        for line in proc.stdout:
            reply = json.loads(line)
            if reply.get("id") == counter and ("result" in reply or "error" in reply):
                if "error" in reply:
                    raise RuntimeError(f"{method}: {reply['error']}")
                return reply["result"]
        raise RuntimeError(f"{method}: the mods service ended")

    try:
        call("hello", {"client": "eawr-mod-sweep", "client_version": "1", "protocol": {"major": 1, "min_minor": 9}})
        results = []
        for method, params in requests:
            result = call(method, params)
            while method == "mods.discover" and result.get("next_cursor"):
                more = call(method, {**params, "cursor": result["next_cursor"]})
                result = {**more, "records": result["records"] + more["records"]}
            results.append(result)
        return results
    finally:
        watchdog.cancel()
        proc.kill()
        proc.wait()


def host_inventory(spec: dict) -> dict:
    """Every installed mod as a leaf, chained the way the launcher chains it (eawr_mods_service chain.resolve)."""
    work = pathlib.Path(spec["work"])
    service = pathlib.Path(spec["service"])
    workshop = pathlib.Path(spec["workshop"])
    manual = []
    for sub in ("corruption/Mods", "GameData/Mods"):
        folder = pathlib.Path(spec["game_root"]) / sub
        if folder.is_dir():
            manual += [str(p) for p in sorted(folder.iterdir()) if p.is_dir()]
    # <library>/steamapps/workshop/content/32470
    discovery = {"steam_libraries": [str(workshop.parents[3])], "steam_roots": [], "manual_folders": manual,
                 "walk_trees": False}
    known = read_json(pathlib.Path(spec["known_chains"])) or {}
    user = work / "service-user"
    records = service_call(service, user, [("mods.discover", discovery)])[0]["records"]
    resolved = service_call(service, user, [("mods.discover", discovery)] + [
        ("chain.resolve", {"leaf": record["key"], "known_chains": known}) for record in records])[1:]
    titles = {row.get("id"): row.get("name") for row in known.get("chains") or []}
    chains = []
    for record, chain in zip(records, resolved):
        layers = chain.get("layers") or []
        reasons = [f"{d.get('code')}: {d.get('message')}" for d in chain.get("diagnostics") or []]
        skipped = ""
        if not layers or any(not layer.get("root") for layer in layers):
            skipped = reasons[0] if reasons else "no mountable layers"
        elif not chain.get("launchable"):
            skipped = reasons[0] if reasons else "the launcher would not launch it"
        number, name = chain_id(record["key"]), record.get("name", "")
        if name == f"Workshop item {number}":
            name = titles.get(number) or name
        chains.append({"id": number, "key": record["key"], "name": name,
                       "layers": layers, "skipped": skipped, "diagnostics": reasons})
    return {"chains": chains}


def chain_id(key: str) -> str:
    """A folder-safe, stable name for a record key (a plain Workshop item is its number)."""
    if match := re.fullmatch(r"workshop:(\d+)", key):
        return match.group(1)
    safe = re.sub(r"[^A-Za-z0-9._-]+", "_", key).strip("_")
    return safe if safe == key else f"{safe[:60]}-{hashlib.sha256(key.encode()).hexdigest()[:8]}"


def kill_tree(pid: int) -> None:
    """End one of our own processes and everything it started (own PID only; nothing is killed by name)."""
    if os.name == "nt":
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(pid)], capture_output=True, timeout=60)
        return
    try:
        os.kill(pid, 9)
    except OSError:
        pass


def command_line(pid: int) -> str:
    """The command line of a running process, "" when it is gone or unreadable."""
    try:
        if os.name == "nt":
            out = subprocess.run(["powershell", "-NoProfile", "-Command",
                                  f"(Get-CimInstance Win32_Process -Filter 'ProcessId={int(pid)}').CommandLine"],
                                 capture_output=True, encoding="utf-8", errors="replace", timeout=60).stdout
            return out.strip()
        return pathlib.Path(f"/proc/{int(pid)}/cmdline").read_text(errors="replace").replace("\0", " ")
    except (OSError, subprocess.SubprocessError, ValueError):
        return ""


def stop_stale_chain(work: pathlib.Path) -> bool:
    """Kill the host-chain an earlier attempt left in `work` (its pid file; only if that pid still runs this script)."""
    pidfile = work / "host-chain.pid"
    try:
        pid = int(pidfile.read_text().strip())
    except (OSError, ValueError):
        return False
    stopped = pid != os.getpid() and "mod_sweep" in command_line(pid)
    if stopped:
        kill_tree(pid)
    pidfile.unlink(missing_ok=True)
    return stopped


def tree_stamp(roots: list[str]) -> dict:
    """(size, mtime) of every file under the roots: a read-only run must leave this untouched."""
    stamp = {}
    for root in roots:
        for folder, _dirs, files in os.walk(root):
            for name in files:
                path = os.path.join(folder, name)
                try:
                    info = os.stat(path)
                except OSError:
                    continue
                stamp[path] = (info.st_size, info.st_mtime_ns)
    return stamp


def changed_files(before: dict, after: dict) -> list[str]:
    return sorted(path for path in before.keys() | after.keys() if before.get(path) != after.get(path))


def run_program(command: list[str], log: pathlib.Path, timeout: int, env: dict) -> tuple[int | None, float, str]:
    """Exit code (None = timed out), wall seconds and the combined output (also kept in `log`)."""
    log.parent.mkdir(parents=True, exist_ok=True)
    flags = getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
    start = time.monotonic()
    with log.open("wb") as stream:
        proc = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT, cwd=str(log.parent), env=env,
                                creationflags=flags)
        try:
            code = proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            kill_tree(proc.pid)
            proc.kill()
            proc.wait()
            code = None
    seconds = round(time.monotonic() - start, 1)
    data = log.read_bytes()
    text = data.decode("utf-8", errors="replace")
    if len(data) > LOG_LIMIT:
        log.write_bytes(data[:LOG_LIMIT // 2] + b"\n... cut ...\n" + data[-LOG_LIMIT // 2:])
    return code, seconds, text


def step_result(code, seconds, text, ok=None, **extra) -> dict:
    ok = code == 0 if ok is None else ok
    error = "" if ok else ("timed out" if code is None else first_error(text) or f"exit {code}")
    result = {"ok": ok, "exit": code, "seconds": seconds, "error": error, "warnings": count_warnings(text),
              "errors": sorted({line.strip()[:400] for line in text.splitlines() if ERROR_LINE.search(line.strip())})[:50]}
    result.update(extra)
    return result


def run_loadcheck(spec, chain, programs: pathlib.Path, out: pathlib.Path, env) -> dict:
    user = out / "loadcheck-user"
    shutil.rmtree(user, ignore_errors=True)
    user.mkdir(parents=True)
    profile = {"format": "eawr-mod-profile", "version": 1, "id": "sweep", "name": "sweep", "order_source": "chain",
               "layers": [{"key": layer["key"], "root": layer["root"]} for layer in chain["layers"]],
               "launch": {"mode": "front-end", "render_thread": "separate"}}
    write_json(user / "profile.json", profile)
    report = user / "report.json"
    code, seconds, text = run_program([str(programs / "eawr_loadcheck.exe"), str(user / "profile.json"), str(user),
                                       str(report), spec["game_root"]], out / "loadcheck.log",
                                      STEP_TIMEOUT["loadcheck"], env)
    data = read_json(report)
    if data:
        write_json(out / "loadcheck.json", data)
    shutil.rmtree(user, ignore_errors=True)
    parsed = parse_loadcheck(data)
    if code != 0 or not data:
        return step_result(code, seconds, text, ok=False)
    return {**step_result(code, seconds, text, ok=parsed["ok"]), **parsed}


def run_campaign(spec, mod_root, programs, out, env) -> dict:
    sim = str(programs / "sim_headless.exe")
    base = ["--game-root", spec["game_root"], "--mod-root", mod_root, "--seed", "1", "--workers", "4"]
    listing = out / "campaigns.json"
    listing.unlink(missing_ok=True)
    # A name no campaign has: the run lists what a lobby can host and stops before preparing one.
    code, seconds, text = run_program([sim, "--galactic", "__list__", *base, "--lobby-prepare", "on", "--census-out",
                                       str(listing)], out / "campaign-list.log", STEP_TIMEOUT["campaign"], env)
    names = hostable_campaigns(read_json(listing))
    if not names:
        return step_result(code, seconds, text, ok=False)
    report = out / "campaign.json"
    code, seconds, text = run_program([sim, "--galactic", names[0], *base, "--live", str(CAMPAIGN_TICKS), "--live-ai",
                                       "on", "--census-out", str(report)], out / "campaign.log",
                                      STEP_TIMEOUT["campaign"], env)
    return step_result(code, seconds, text, campaign=names[0])


def run_battle(spec, mod_root, programs, out, env) -> dict:
    report = out / "battle.json"
    code, seconds, text = run_program(
        [str(programs / "sim_headless.exe"), "--skirmish", "m2", "--game-root", spec["game_root"], "--mod-root",
         mod_root, "--seat1-faction", "Empire", "--seat2-faction", "Rebel", "--both-ai", "--seed", "1",
         "--ai-report-out", str(report), "--ticks", str(BATTLE_TICKS), "--workers", "4"],
        out / "battle.log", STEP_TIMEOUT["battle"], env)
    return step_result(code, seconds, text)


def build_key(programs: pathlib.Path) -> str:
    digest = hashlib.sha256()
    for name in PROGRAMS:
        digest.update((programs / name).read_bytes())
    return digest.hexdigest()[:16]


def host_chain(spec: dict, chain: dict) -> dict:
    """All steps of one chain for every build. Finished (build, step) pairs of an earlier attempt are kept."""
    work = pathlib.Path(spec["work"])
    out = work / "chains" / chain["id"]
    out.mkdir(parents=True, exist_ok=True)
    stop_stale_chain(work)
    (work / "host-chain.pid").write_text(str(os.getpid()))
    result = read_json(out / "result.json") or {}
    result.update({"id": chain["id"], "name": chain["name"], "layers": chain["layers"], "skipped": chain["skipped"]})
    result.setdefault("builds", {})
    try:
        if not chain["skipped"]:
            run_chain_steps(spec, chain, out, result)
    finally:
        (work / "host-chain.pid").unlink(missing_ok=True)
    write_json(out / "result.json", result)
    return result


def run_chain_steps(spec: dict, chain: dict, out: pathlib.Path, result: dict) -> None:
    layer_roots = [layer["root"] for layer in chain["layers"]]
    mod_root = ";".join(layer_roots)
    builds = {label: pathlib.Path(folder) for label, folder in spec["builds"].items()}
    # One unmeasured pass of the load check first: the first build must not pay for a cold file cache.
    warm = any(result["builds"].get(label, {}).get("key") != build_key(path) for label, path in builds.items())
    # A folder of its own per attempt, so a leftover of an earlier one is never shared.
    scratch = out / f"scratch-{os.getpid()}"
    warm_folder = out / f"warm-{os.getpid()}"
    env = {**os.environ, "APPDATA": str(scratch), "LOCALAPPDATA": str(scratch), "EAWR_LOAD_PROFILE": ""}
    inputs = [spec["game_root"], *layer_roots]
    stamp = tree_stamp(inputs)
    try:
        scratch.mkdir(exist_ok=True)
        if warm:
            run_loadcheck(spec, chain, next(iter(builds.values())), warm_folder, env)
        for label, programs in builds.items():
            key = build_key(programs)
            entry = result["builds"].get(label)
            if not entry or entry.get("key") != key:
                entry = result["builds"][label] = {"key": key, "steps": {}}
            for step in STEPS:
                if step in entry["steps"]:
                    continue
                folder = out / label
                folder.mkdir(exist_ok=True)
                if step == "loadcheck":
                    entry["steps"][step] = run_loadcheck(spec, chain, programs, folder, env)
                elif step == "campaign":
                    entry["steps"][step] = run_campaign(spec, mod_root, programs, folder, env)
                else:
                    entry["steps"][step] = run_battle(spec, mod_root, programs, folder, env)
                write_json(out / "result.json", result)
    finally:
        shutil.rmtree(warm_folder, ignore_errors=True)
        shutil.rmtree(scratch, ignore_errors=True)
        # Read-only proof: nothing under the game folder or the mounted mod folders may have changed.
        result["inputs_changed"] = changed_files(stamp, tree_stamp(inputs))[:50]


# ---------------------------------------------------------------- controller

def log(message: str) -> None:
    print(f"{datetime.datetime.now():%H:%M:%S} mod-sweep: {message}", flush=True)


class Local:
    name = "local"

    def __init__(self, args, out):
        self.game_root, self.workshop = args.game_root, args.workshop
        self.work = out / "host"

    def stage(self, builds: dict, service: pathlib.Path) -> dict:
        return {"work": str(self.work), "game_root": self.game_root, "workshop": self.workshop,
                "known_chains": str(KNOWN_CHAINS), "service": str(service),
                "builds": {label: str(path) for label, path in builds.items()}}

    def call(self, command: str, payload: dict, timeout: int) -> dict:
        write_json(self.work / "request.json", payload)
        proc = subprocess.run([sys.executable, str(pathlib.Path(__file__)), command, str(self.work / "request.json")],
                              timeout=timeout)
        if proc.returncode:
            raise RuntimeError(f"{command} exit {proc.returncode}")
        return read_json(self.work / "response.json")

    def stop(self) -> None:
        stop_stale_chain(self.work)

    def fetch(self, chain: str, destination: pathlib.Path) -> None:
        shutil.copytree(self.work / "chains" / chain, destination, dirs_exist_ok=True)


class Remote:
    def __init__(self, args, out):
        table = read_json(ROOT / "config" / "build-hosts.json")
        local = read_json(ROOT / "config" / "build-hosts.local.json")
        hosts = (local or table)["windows"]
        wanted = args.host.lower()
        self.row = next(h for h in hosts if wanted in [h["name"].lower(), *[a.lower() for a in h.get("aliases", [])]])
        self.name = self.row["name"]
        self.game_root = args.game_root or self.row["gameRoot"]
        self.workshop = args.workshop or str(pathlib.PureWindowsPath(self.row["modRoot"]).parent)
        self.work = f"{self.row['base']}\\mod-sweep\\{out.name}"
        identity = os.path.expanduser(self.row["identity"])
        self.options = ["-o", "BatchMode=yes", "-o", "ConnectTimeout=20", "-o", "ServerAliveInterval=30",
                        "-o", "ServerAliveCountMax=10", "-i", identity]
        self.target = f"{self.row['user']}@{self.row['address']}"
        self.out = out

    def ssh(self, command: str, timeout: int) -> str:
        proc = subprocess.run(["ssh", "-n", *self.options, self.target, command], capture_output=True,
                              encoding="utf-8", errors="replace", timeout=timeout)
        if proc.returncode:
            raise RuntimeError(f"ssh exit {proc.returncode}: {(proc.stderr or proc.stdout)[-600:]}")
        return proc.stdout

    def scp(self, sources: list[str], destination: str, timeout: int = 900) -> None:
        # Forward slashes: scp takes a local backslash path as one file name.
        sources = [s.replace(chr(92), "/") for s in sources]
        subprocess.run(["scp", "-q", "-r", *self.options, *sources, destination.replace(chr(92), "/")],
                       check=True, timeout=timeout)

    def remote_path(self, path: str) -> str:
        return f"{self.target}:{path.replace(chr(92), '/')}"

    def stage(self, builds: dict, service: pathlib.Path) -> dict:
        folders = [f"{self.work}\\bin\\{label}" for label in builds] + [f"{self.work}\\bin\\service"]
        # The pool's SSH shell is PowerShell.
        self.ssh("New-Item -ItemType Directory -Force -Path " + ",".join(f"'{f}'" for f in folders) + " | Out-Null", 60)
        for label, path in builds.items():
            self.scp([str(path / name) for name in PROGRAMS], self.remote_path(f"{self.work}\\bin\\{label}"))
        self.scp([str(service)], self.remote_path(f"{self.work}\\bin\\service"))
        self.scp([str(pathlib.Path(__file__)), str(KNOWN_CHAINS)], self.remote_path(self.work))
        return {"work": self.work, "game_root": self.game_root, "workshop": self.workshop,
                "known_chains": f"{self.work}\\{KNOWN_CHAINS.name}",
                "service": f"{self.work}\\bin\\service\\{SERVICE}",
                "builds": {label: f"{self.work}\\bin\\{label}" for label in builds}}

    def call(self, command: str, payload: dict, timeout: int) -> dict:
        request = self.out / "request.json"
        write_json(request, payload)
        self.scp([str(request)], self.remote_path(f"{self.work}\\request.json"), 120)
        self.ssh(f'python "{self.work}\\{pathlib.Path(__file__).name}" {command} "{self.work}\\request.json"', timeout)
        response = self.out / "response.json"
        self.scp([self.remote_path(f"{self.work}\\response.json")], str(response), 120)
        return read_json(response)

    def stop(self) -> None:
        """End a host-chain left running by a timed-out or interrupted call (best effort, over a fresh ssh)."""
        request = self.out / "stop.json"
        write_json(request, {})
        self.scp([str(request)], self.remote_path(f"{self.work}\\stop.json"), 120)
        self.ssh(f'python "{self.work}\\{pathlib.Path(__file__).name}" host-stop "{self.work}\\stop.json"', 300)

    def fetch(self, chain: str, destination: pathlib.Path) -> None:
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.rmtree(destination, ignore_errors=True)
        self.scp([self.remote_path(f"{self.work}\\chains\\{chain}")], str(destination))


def scheduler_busy(args, host: str) -> str:
    """Why the next chain should wait, or "": a queued P1 job, or work running on the sweep's host."""
    if not (args.sched_url and args.sched_token_file):
        return ""
    sys.path.insert(0, str(ROOT))
    try:
        from tools.sched.client import Client
        from tools.sched.tokenfile import read_token
        state = Client(args.sched_url, read_token(args.sched_token_file), timeout=15).state()
    except Exception as exc:  # an unreachable scheduler must not end an unattended sweep
        log(f"scheduler state unreadable ({type(exc).__name__}); going on")
        return ""
    if any(str(job.get("class") or job.get("queue_class") or "").upper() == "P1" for job in state.get("queue") or []):
        return "p1"
    row = {k.upper(): v for k, v in (state.get("hosts") or {}).items()}.get(host.upper()) or {}
    return "busy" if row.get("running") else ""


def rig_queue(args, *extra: str) -> str:
    proc = subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-File", str(ROOT / "tools/rig/Invoke-RigQueue.ps1"),
                           *extra], capture_output=True, encoding="utf-8", errors="replace",
                          timeout=args.lease_wait + 300)
    if proc.returncode:
        raise RuntimeError(f"rig queue: {(proc.stderr or proc.stdout)[-400:]}")
    return proc.stdout


def lease_token(path: pathlib.Path) -> str:
    """The token Invoke-RigQueue.ps1 -Action Enter wrote to its -TokenFile; the file is removed."""
    try:
        token = path.read_text(encoding="utf-8-sig").strip() if path.is_file() else ""
    finally:
        path.unlink(missing_ok=True)
    if not re.fullmatch(r"[0-9A-Za-z-]+", token):
        raise RuntimeError("rig queue: no lease token in its -TokenFile")
    return token


def wait_turn(args, host: str) -> None:
    """P1 work is waited out; other work on the host only for --busy-wait seconds (then low priority shares it)."""
    started, said = time.monotonic(), ""
    while reason := scheduler_busy(args, host):
        if reason == "busy" and time.monotonic() - started > args.busy_wait:
            return
        if reason != said:
            log(f"waiting: {'P1 job queued' if reason == 'p1' else host + ' is running scheduler work'}")
            said = reason
        time.sleep(60)


def acquire_lease(args, host: str, chain: str) -> str:
    """A low-priority lease on the host's rig lane. A busy lane is waited out for as long as it takes."""
    while True:
        try:
            with tempfile.TemporaryDirectory() as folder:
                token_file = pathlib.Path(folder, "lease.token")
                rig_queue(args, "-Action", "Enter", "-Machine", host, "-Kind", "other", "-Priority", "low",
                          "-Measurement", "no", "-Label", f"mod-sweep {chain}", "-LeaseSeconds", "3600",
                          "-TimeoutSeconds", str(args.lease_wait), "-TokenFile", str(token_file))
                return lease_token(token_file)
        except (RuntimeError, subprocess.SubprocessError) as exc:
            log(f"still waiting for the {host} lane: {str(exc)[-200:]}")
            time.sleep(60)


def extract_build(source: pathlib.Path, destination: pathlib.Path) -> list[str]:
    """Extract the sweep executables from either kind of cross job folder."""
    sys.path.insert(0, str(ROOT / "tools/offload"))
    import cross_chunks
    with tempfile.TemporaryDirectory(prefix=".mod-extract-", dir=source) as scratch:
        archive, expected = cross_chunks.program_archive(source, pathlib.Path(scratch), {*PROGRAMS, SERVICE})
        return extract_programs(archive, expected, destination)


def extract_programs(archive: pathlib.Path, expected: str, destination: pathlib.Path) -> list[str]:
    digest = hashlib.sha256()
    with archive.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    if digest.hexdigest() != expected:
        raise ValueError("cross output digest mismatch")
    destination.mkdir(parents=True, exist_ok=True)
    found = []
    with tarfile.open(archive, "r:gz") as tar:
        for member in tar:
            name = member.name.rsplit("/", 1)[-1]
            if member.isfile() and name in (*PROGRAMS, SERVICE):
                with tar.extractfile(member) as data, (destination / name).open("wb") as target:
                    shutil.copyfileobj(data, target)
                found.append(name)
    return sorted(found)


def controller(args) -> int:
    out = pathlib.Path(args.out or ROOT / "out" / "mod-sweep" / f"{datetime.date.today():%Y-%m-%d}").resolve()
    out.mkdir(parents=True, exist_ok=True)
    builds, commits = {}, {}
    for entry in args.build:
        label, _, folder = entry.partition("=")
        if not folder or not re.fullmatch(r"[A-Za-z0-9_-]+", label):
            raise SystemExit(f"--build wants <label>=<folder>, got {entry!r}")
        path = pathlib.Path(folder).resolve()
        missing = [name for name in PROGRAMS if not (path / name).is_file()]
        if missing:
            raise SystemExit(f"build {label}: {', '.join(missing)} not in {path}")
        builds[label] = path
        commits[label] = (read_json(path / "commit.json") or {}).get("commit", "unknown")
    folders = [pathlib.Path(args.service)] if args.service else list(builds.values())
    service = next((path / SERVICE for path in folders if (path / SERVICE).is_file()), None)
    if not service:
        raise SystemExit(f"no {SERVICE} in the build folders; give --service <folder>")
    if not args.local and not args.host:
        raise SystemExit("give --host <pool host> or --local with --game-root and --workshop")
    target = Local(args, out) if args.local else Remote(args, out)
    spec = target.stage(builds, service)
    inventory = read_json(out / "inventory.json")
    if not inventory or args.rescan:
        inventory = target.call("host-inventory", {"spec": spec}, 1800)
        write_json(out / "inventory.json", inventory)
    chains = inventory["chains"]
    if args.mods != "all":
        wanted = {m.strip() for m in args.mods.split(",") if m.strip()}
        chains = [c for c in chains if c["key"] in wanted or c["id"] in wanted]
    meta = {"date": out.name, "host": target.name, "commits": commits}
    labels = list(builds)
    log(f"{len(chains)} chains ({sum(not c['skipped'] for c in chains)} to run) on {target.name}; results in {out}")
    if args.list:
        for chain in chains:
            print(f"{chain['id']}  layers={len(chain['layers'])}  {chain['name']}  {chain['skipped']}")
        return 0

    def results():
        return [r for c in chains if (r := read_json(out / "chains" / c["id"] / "result.json"))]

    def write_summary():
        summary = build_summary(results(), labels, len(chains), meta)
        write_json(out / "summary.json", summary)
        (out / "summary.md").write_text(summary_markdown(summary), encoding="utf-8")

    def complete(chain):
        result = read_json(out / "chains" / chain["id"] / "result.json")
        if not result:
            return False
        return bool(chain["skipped"]) or all(
            (result.get("builds", {}).get(label) or {}).get("key") == build_key(path)
            and set((result["builds"][label].get("steps") or {})) >= set(STEPS) for label, path in builds.items())

    failures = []
    for number, chain in enumerate(chains, 1):
        if complete(chain):
            continue
        if chain["skipped"]:
            write_json(out / "chains" / chain["id"] / "result.json",
                       {"id": chain["id"], "name": chain["name"], "layers": chain["layers"],
                        "skipped": chain["skipped"], "builds": {}})
            write_summary()
            continue
        for attempt in (1, 2, 3):
            token, fetched = None, False
            try:
                wait_turn(args, target.name)
                if args.lease and not args.local:
                    token = acquire_lease(args, target.name, chain["id"])
                log(f"[{number}/{len(chains)}] {chain['id']} {chain['name']}")
                target.call("host-chain", {"spec": spec, "chain": chain}, 2 * sum(STEP_TIMEOUT.values()) + 1800)
                target.fetch(chain["id"], out / "chains" / chain["id"])
                fetched = True
                break
            except (RuntimeError, OSError, subprocess.SubprocessError) as exc:
                log(f"{chain['id']} attempt {attempt} failed: {exc}")
                if attempt == 3:
                    failures.append(chain["id"])
                else:
                    time.sleep(120)
            finally:
                # The remote chain ends first; only then does the lease go (an orphan must not outlive it).
                try:
                    if not fetched:
                        target.stop()
                except (RuntimeError, OSError, subprocess.SubprocessError) as exc:
                    log(f"could not stop the host chain ({exc}); the lease is kept until it expires")
                    token = None
                if token:
                    try:
                        rig_queue(args, "-Action", "Exit", "-Token", token, "-Machine", target.name)
                    except (RuntimeError, subprocess.SubprocessError) as exc:
                        log(f"lease release failed (it expires by itself): {exc}")
        write_summary()
    write_summary()
    log(f"done; {len(failures)} chains could not be run{': ' + ', '.join(failures) if failures else ''}; "
        f"{out / 'summary.md'}")
    return 1 if failures else 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run", help="sweep every chain (resumes an earlier run in the same --out)")
    run.add_argument("--build", action="append", required=True,
                     help="<label>=<folder with sim_headless.exe and eawr_loadcheck.exe>; first = under test, "
                          "second = compared against")
    run.add_argument("--service", help=f"folder with {SERVICE} (default: one of the build folders)")
    run.add_argument("--host", help="pool host from config/build-hosts.json that holds the game and the mods")
    run.add_argument("--local", action="store_true", help="run on this machine instead of over SSH")
    run.add_argument("--game-root", help="game folder (default: the host's gameRoot)")
    run.add_argument("--workshop", help="<library>/steamapps/workshop/content/32470 (default: from the host's modRoot)")
    run.add_argument("--mods", default="all", help="'all' or comma-separated Workshop ids / record keys")
    run.add_argument("--out", help="results folder (default out/mod-sweep/<date>)")
    run.add_argument("--list", action="store_true", help="print the chains and stop")
    run.add_argument("--rescan", action="store_true", help="redo the mod inventory of an existing --out")
    run.add_argument("--lease", action="store_true", help="hold a low-priority rig-queue lease per chain")
    run.add_argument("--lease-wait", type=int, default=3600)
    run.add_argument("--busy-wait", type=int, default=1200, help="longest wait for the host to run no scheduler job")
    run.add_argument("--sched-url", default=os.environ.get("SCHED_URL", ""))
    run.add_argument("--sched-token-file", default=os.environ.get("SCHED_TOKEN_FILE", ""))
    extract = commands.add_parser("extract", help="take the executables out of a linux_cross_build.py --keep-outputs folder")
    extract.add_argument("cross", type=pathlib.Path)
    extract.add_argument("destination", type=pathlib.Path)
    extract.add_argument("--commit", required=True)
    stop = commands.add_parser("host-stop")
    stop.add_argument("request", type=pathlib.Path)
    for name in ("host-inventory", "host-chain"):
        commands.add_parser(name).add_argument("request", type=pathlib.Path)
    args = parser.parse_args(argv)
    if args.command == "run":
        return controller(args)
    if args.command == "extract":
        found = extract_build(args.cross, args.destination)
        write_json(args.destination / "commit.json", {"commit": args.commit})
        print("\n".join(found))
        return 0 if found else 1
    if args.command == "host-stop":
        stop_stale_chain(args.request.parent)
        return 0
    request = read_json(args.request)
    response = args.request.with_name("response.json")
    response.unlink(missing_ok=True)
    value = host_inventory(request["spec"]) if args.command == "host-inventory" else host_chain(
        request["spec"], request["chain"])
    write_json(response, value)
    return 0


if __name__ == "__main__":
    sys.exit(main())
