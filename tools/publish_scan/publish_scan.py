#!/usr/bin/env python3
"""Publish scan: the checks every commit of the public tree must pass.

Runs over a source tree (default: the repository root) and fails on any hit of:

- security: private IPv4 addresses, user-profile and home paths, binary addresses in the
  original game's image range, decompiler auto-names, SSH key file names, `.lan` host names;
- clean-room: engine-style names (tools/cleanroom_check.py's pattern and allowlist) in every file
  with hash-pinned exceptions for reviewed upstream files;
- assets: game asset file types, images that are not on the reviewed allowlist (by SHA-256), and
  binary files that are not on the allowlist;
- readme: names the README must not carry;
- gitleaks (with --gitleaks): the pinned gitleaks release, fetched and checked by SHA-256.

The rules live in tools/publish_scan/config.json. CI runs this on every push and pull request:
  python tools/publish_scan/publish_scan.py --gitleaks
Exit 0 clean, 1 hits, 2 usage or environment error.
"""

from __future__ import annotations

import argparse
import fnmatch
import hashlib
import importlib.util
import io
import json
import platform
import re
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path
from typing import Any, Iterable

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/common"))
from eawr_python_helpers import sha256_file  # noqa: E402

HERE = Path(__file__).resolve().parent
CONFIG = HERE / "config.json"
TEXT_LIMIT = 64 * 1024 * 1024


class ScanError(Exception):
    pass


def pinned_digest(path: Path, relpath: str, digest: str, scan: dict[str, Any]) -> str:
    """The digest a pin is compared with. Reviewed non-UTF-8 text (text_encodings) is pinned with LF line
    endings, and a Windows checkout (core.autocrlf) writes CRLF, so such files are hashed as LF."""
    if relpath not in scan.get("text_encodings", {}):
        return digest
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


def read_text(path: Path, encoding: str = "utf-8") -> str | None:
    """Decode text with UTF-8 or an explicitly reviewed encoding; return None for other files."""
    if path.stat().st_size > TEXT_LIMIT:
        return None
    data = path.read_bytes()
    if b"\0" in data[:8192]:
        return None
    try:
        return data.decode(encoding)
    except UnicodeDecodeError:
        return None


def matches(relpath: str, pattern: str) -> bool:
    return relpath.startswith(pattern) if pattern.endswith("/") else fnmatch.fnmatchcase(relpath, pattern)


def tree_files(root: Path) -> list[Path]:
    """Tracked files when root is a git checkout, else every file (an export stage)."""
    if (root / ".git").exists():
        out = subprocess.run(["git", "ls-files", "-z"], cwd=root, capture_output=True, check=True).stdout
        return [root / name for name in out.decode("utf-8").split("\0") if name and (root / name).is_file()]
    return sorted(path for path in root.rglob("*") if path.is_file() and ".git" not in path.relative_to(root).parts)


def rel(path: Path, root: Path) -> str:
    return path.relative_to(root).as_posix()


def load_config(path: Path = CONFIG) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


SOURCE_SUFFIXES = {".cpp", ".hpp", ".h", ".py", ".gd", ".ps1"}
RAW_STRING = re.compile(r'R"([^\s()\\]{0,16})\(')


def _line_offsets(text: str) -> Iterable[tuple[int, str]]:
    offset = 0
    for line in text.splitlines(keepends=True):
        content = line.rstrip("\r\n")
        yield offset, content
        offset += len(line)


def source_code_mask(text: str, suffix: str) -> list[bool]:
    """Mark code characters, leaving quoted strings and comments visible to the scanner."""
    mask = [False] * len(text)
    i = 0
    block = ""
    quote = ""
    raw_quote = False
    while i < len(text):
        if block:
            if text.startswith(block, i):
                i += len(block)
                block = ""
            else:
                i += 1
        elif quote:
            if suffix == ".ps1" and len(quote) == 1 and text.startswith(quote * 2, i):
                i += 2
            elif text.startswith(quote, i):
                i += len(quote)
                quote = ""
                raw_quote = False
            elif (not raw_quote and text[i] == ("`" if suffix == ".ps1" else "\\")):
                i += 2
            else:
                i += 1
        elif suffix in {".cpp", ".hpp", ".h"} and text.startswith("/*", i):
            block = "*/"
            i += 2
        elif suffix == ".ps1" and text.startswith("<#", i):
            block = "#>"
            i += 2
        elif suffix in {".cpp", ".hpp", ".h"} and (raw := RAW_STRING.match(text, i)):
            quote = ")" + raw.group(1) + '"'
            raw_quote = True
            i = raw.end()
        elif suffix == ".ps1" and text.startswith(('@"', "@'"), i):
            quote = text[i + 1] + "@"
            i += 2
        elif (suffix in {".cpp", ".hpp", ".h"} and text.startswith("//", i)) or (
                suffix in {".py", ".gd", ".ps1"} and text[i] == "#"):
            end = text.find("\n", i)
            i = len(text) if end < 0 else end
        elif text[i] in "\"'":
            quote = text[i] * 3 if suffix in {".py", ".gd"} and text.startswith(text[i] * 3, i) else text[i]
            i += len(quote)
        else:
            mask[i] = True
            i += 1
    return mask


def lan_member_access(line: str, match: re.Match[str], code: list[bool]) -> bool:
    """Only suppress a syntactic member token, never a URL, path, or host with a port."""
    start, end = match.span()
    if not all(code[start:end]) or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*\.lan", match.group()):
        return False
    if start and line[start - 1] in "/\\:@-":
        return False
    if end < len(line) and line[end] in ":/-":
        return False
    return True


def security_scan(root: Path, config: dict[str, Any], files: Iterable[Path],
                  extra_regex: dict[str, str] | None = None, extra_terms: Iterable[str] = ()) -> list[str]:
    scan = config["security"]
    patterns = [(name, re.compile(regex)) for name, regex in {**scan["regex"], **(extra_regex or {})}.items()]
    terms = sorted(set(extra_terms), key=len, reverse=True)
    term_pattern = re.compile("|".join(re.escape(t) for t in terms), re.I) if terms else None
    allowed = [(item["path"], re.compile(item["regex"]), item["patterns"],
                re.compile(item["value_regex"]) if "value_regex" in item else None,
                bool(item.get("match_only")))
               for item in scan["allow"]]
    identifiers = {(item["path"], item["identifier"]) for item in scan.get("identifier_allow", [])}
    # Owner-approved public service names exempt only their exact DNS token, never
    # a neighbouring private name on the same line or another subdomain.
    public_hosts = [re.compile(r"(?<![\w.-])" + re.escape(host) + r"(?![\w.-])", re.I)
                    for host in scan.get("public_hosts", [])]
    # These two patterns never use context regexes: only reviewed full-line bytes
    # in an exact file can suppress them. New or changed text always needs review.
    exact_patterns = {"lan-host", "private-ipv4"}
    exact_lines = {(item["path"], item["sha256"], name)
                   for item in scan.get("exact_line_allow", []) for name in item["patterns"]
                   if name in exact_patterns}
    hits = []
    for path in files:
        relpath = rel(path, root)
        text = read_text(path, config["assets"].get("text_encodings", {}).get(relpath, "utf-8"))
        code_lines = []
        if (text is not None and path.suffix.lower() in SOURCE_SUFFIXES
                and re.search(r"\.lan\b", text)):
            mask = source_code_mask(text, path.suffix.lower())
            code_lines = [mask[start:start + len(line)] for start, line in _line_offsets(text)]
        lines = [(0, relpath)] + list(enumerate(text.splitlines(), 1)) if text is not None else [(0, relpath)]
        for number, line in lines:
            line_digest = hashlib.sha256(line.encode("utf-8")).hexdigest()
            found = [(name, m, False) for name, rx in patterns for m in rx.finditer(line)]
            if term_pattern is not None:
                found += [("private-name", m, True) for m in term_pattern.finditer(line)]
            for name, match, private_term in found:
                value = match.group(0)
                if (number and name == "lan-host" and name not in (extra_regex or {})
                        and code_lines and lan_member_access(line, match, code_lines[number - 1])):
                    continue
                if private_term and number and any(
                        host.start() <= match.start() and host.end() >= match.end()
                        for rx in public_hosts for host in rx.finditer(line)):
                    continue
                if private_term and any(
                        (relpath, token.group(0)) in identifiers
                        and token.start() <= match.start() and token.end() >= match.end()
                        for token in re.finditer(r"(?<!\w)[A-Za-z_][A-Za-z0-9_]*(?!\w)", line)):
                    continue
                if number and name not in (extra_regex or {}) and (relpath, line_digest, name) in exact_lines:
                    continue
                if number and name not in (extra_regex or {}) and name not in exact_patterns | {"private-name"} and any(
                        name in names and matches(relpath, p) and rx.search(line)
                        and (value_rx is None or value_rx.fullmatch(value))
                        and (not match_only or any(context.start() <= match.start()
                                                  and context.end() >= match.end()
                                                  for context in rx.finditer(line)))
                        for p, rx, names, value_rx, match_only in allowed):
                    continue
                hits.append(f"{relpath}:{number}: {name}: {value}")
    return hits


def cleanroom_module(root: Path) -> Any:
    """The scanned tree's own tools/cleanroom_check.py (its pattern, allowlist and Lua API names)."""
    spec = importlib.util.spec_from_file_location("publish_cleanroom_check", root / "tools" / "cleanroom_check.py")
    if spec is None or spec.loader is None:
        raise ScanError("tools/cleanroom_check.py not found in the scanned tree")
    module = importlib.util.module_from_spec(spec)
    previous, sys.dont_write_bytecode = sys.dont_write_bytecode, True  # no __pycache__ in the scanned tree
    try:
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = previous
    return module


def cleanroom_scan(root: Path, config: dict[str, Any], files: Iterable[Path]) -> list[str]:
    checker = cleanroom_module(root)
    allowed = frozenset(checker.lua_api_names())
    skip = config["cleanroom"]["skip"]
    hits = []
    for path in files:
        relpath = rel(path, root)
        if any(matches(relpath, p) for p in skip):
            continue
        text = read_text(path, config["assets"].get("text_encodings", {}).get(relpath, "utf-8"))
        if text is None:
            continue
        for number, line in [(0, relpath)] + list(enumerate(text.splitlines(), 1)):
            hits.extend(f"{relpath}:{number}: {token}" for token, _, _ in checker.line_tokens(line, allowed))
    return hits


def generated_file(relpath: str, config: dict[str, Any]) -> bool:
    rules = config["generated"]
    path = Path(relpath)
    return (any(part in rules["directories"] for part in path.parts[:-1])
            or path.suffix.lower() in rules["suffixes"]
            or any(fnmatch.fnmatchcase(path.name, pattern) for pattern in rules["names"]))


def asset_scan(root: Path, config: dict[str, Any], files: Iterable[Path],
               retail_hashes: set[str] | None = None) -> list[str]:
    scan = config["assets"]
    banned = {suffix.lower() for suffix in scan["retail_suffixes"]}
    images = {suffix.lower() for suffix in scan["image_suffixes"]}
    hits = []
    # The reviewed release layer has an exact path, size and hash for every file;
    # all other layer content remains forbidden, including different case or bytes.
    manifest_path = root / "tools/release/revised-layer-manifest.json"
    approved = {}
    if manifest_path.is_file():
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        if manifest.get("schema") != 1 or not isinstance(manifest.get("files"), dict):
            raise ScanError("invalid reviewed release layer manifest")
        approved = {"Revised/" + name: entry for name, entry in manifest["files"].items()}
    for path in files:
        relpath = rel(path, root)
        suffix = path.suffix.lower()
        entry = approved.get(relpath)
        reviewed = bool(entry and entry.get("size") == path.stat().st_size and entry.get("sha256") == sha256_file(path))
        if relpath.casefold().startswith(("layers/", "revised/")) and not reviewed:
            hits.append(f"{relpath}: private layer must not be published")
        if generated_file(relpath, config):
            hits.append(f"{relpath}: generated file must not be published")
        if suffix in banned and not reviewed and not any(matches(relpath, p) for p in scan["retail_suffix_allow"]):
            hits.append(f"{relpath}: game asset type {suffix}")
            continue
        digest = sha256_file(path)
        if retail_hashes is not None and digest in retail_hashes:
            hits.append(f"{relpath}: byte-identical to a retail file")
        if suffix in images:
            if scan["image_allowlist"].get(relpath) != digest:
                hits.append(f"{relpath}: image not on the reviewed allowlist (sha256 {digest})")
        elif not reviewed and read_text(path) is None and scan["binary_allowlist"].get(relpath) != pinned_digest(path, relpath,
                                                                                               digest, scan):
            hits.append(f"{relpath}: binary file not on the allowlist")
    return hits


def readme_scan(root: Path, config: dict[str, Any]) -> list[str]:
    readme = root / "README.md"
    if not readme.is_file():
        return ["README.md is missing"]
    text = readme.read_text(encoding="utf-8").casefold()
    return [f"README.md names '{term}'" for term in config["readme"]["forbidden"] if term.casefold() in text]


def gitleaks_binary(config: dict[str, Any], cache: Path) -> Path:
    pin = config["gitleaks"]
    system = platform.system().lower()
    machine = platform.machine().lower()
    key = "windows_x64" if system == "windows" else ("linux_arm64" if machine in {"aarch64", "arm64"} else "linux_x64")
    if system == "darwin":
        key = "darwin_arm64" if machine == "arm64" else "darwin_x64"
    asset = pin["assets"][key]
    tools = cache / f"gitleaks-{pin['version']}-{key}"
    binary = tools / ("gitleaks.exe" if system == "windows" else "gitleaks")
    if binary.is_file():
        return binary
    tools.mkdir(parents=True, exist_ok=True)
    url = f"https://github.com/gitleaks/gitleaks/releases/download/v{pin['version']}/{asset['file']}"
    with urllib.request.urlopen(url, timeout=120) as response:  # noqa: S310 (pinned https URL)
        data = response.read()
    if hashlib.sha256(data).hexdigest() != asset["sha256"]:
        raise ScanError(f"gitleaks {asset['file']} does not match its pinned SHA-256")
    if asset["file"].endswith(".zip"):
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            archive.extract(binary.name, tools)
    else:
        with tarfile.open(fileobj=io.BytesIO(data)) as archive:
            archive.extract(binary.name, tools)  # noqa: S202 (pinned release, SHA-256 checked)
    binary.chmod(0o755)
    return binary


def gitleaks_scan(root: Path, config: dict[str, Any], report: Path, cache: Path) -> list[str]:
    binary = gitleaks_binary(config, cache)
    report.parent.mkdir(parents=True, exist_ok=True)
    command = [str(binary), "dir", ".", "--no-banner", "--redact", "--exit-code", "1",
               "--config", str(HERE / "gitleaks.toml"),
               "--report-format", "json", "--report-path", str(report.resolve())]
    result = subprocess.run(command, cwd=root, capture_output=True, text=True)
    if result.returncode not in (0, 1):
        raise ScanError(f"gitleaks failed: {result.stderr.strip()[:400]}")
    findings = json.loads(report.read_text(encoding="utf-8") or "[]") if report.is_file() else []
    return [f"{item.get('File')}:{item.get('StartLine')}: {item.get('RuleID')}" for item in findings]


def scan(root: Path, config: dict[str, Any], *, gitleaks_report: Path | None = None, cache: Path | None = None,
         extra_regex: dict[str, str] | None = None, extra_terms: Iterable[str] = (),
         retail_hashes: set[str] | None = None) -> dict[str, list[str]]:
    files = tree_files(root)
    results = {
        "readme": readme_scan(root, config),
        "security": security_scan(root, config, files, extra_regex, extra_terms),
        "cleanroom": cleanroom_scan(root, config, files),
        "assets": asset_scan(root, config, files, retail_hashes),
    }
    if gitleaks_report is not None:
        results["gitleaks"] = gitleaks_scan(root, config, gitleaks_report, cache or root / "out" / "publish-scan")
    return results


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=HERE.parents[1])
    parser.add_argument("--gitleaks", action="store_true", help="also run the pinned gitleaks release")
    parser.add_argument("--out", type=Path, help="where gitleaks and its report go (default <root>/out/publish-scan)")
    args = parser.parse_args(argv)
    root = args.root.resolve()
    out = (args.out or root / "out" / "publish-scan").resolve()
    try:
        results = scan(root, load_config(), gitleaks_report=out / "gitleaks.json" if args.gitleaks else None,
                       cache=out)
    except (ScanError, OSError, ValueError, KeyError) as error:
        print(f"publish_scan: {error}", file=sys.stderr)
        return 2
    total = 0
    for name, hits in results.items():
        for hit in hits:
            print(f"[{name}] {hit}")
        total += len(hits)
    print(f"publish_scan: {total} hit(s) " + ", ".join(f"{k} {len(v)}" for k, v in results.items()))
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
