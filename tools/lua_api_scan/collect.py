"""Collect the effective Lua scripts of a mod profile from the layer roots (no hard-coded mod paths).

Layer ids come from the shared profile list (docs/tag-coverage/coverage-profiles.json) or from the scan config;
the directory of each layer comes from a local roots mapping (layer id -> directory), or is found by id under a
workshop root. Stock scripts are the base of every mod profile (a mod only replaces the files it ships).
"""
from __future__ import annotations

import dataclasses
import json
import os
import re
from pathlib import Path


class CollectError(RuntimeError):
    pass


@dataclasses.dataclass(frozen=True)
class ScriptFile:
    logical: str  # lower-case 'data/scripts/...' path
    layer: str  # layer id the winning bytes come from
    path: Path

    def read(self) -> bytes:
        return self.path.read_bytes()


@dataclasses.dataclass
class Profile:
    id: str
    title: str
    layers_leaf_first: list[str]
    owner_stack: bool
    scripts: dict[str, ScriptFile]  # logical path -> winning file
    missing_layers: list[str]
    meg_lua_unscanned: int = 0


def load_profiles(repo: Path, config: dict) -> list[dict]:
    shared = json.loads((repo / config["profiles_source"]).read_text(encoding="utf-8"))
    layers = {p["id"]: p["layers_leaf_first"] for p in shared["profiles"]}
    out = []
    for row in config["profiles"]:
        layer_list = row.get("layers_leaf_first") or layers.get(row["id"])
        if layer_list is None:
            raise CollectError(f"profile {row['id']}: no layers in the config or the shared profile list")
        out.append({"id": row["id"], "title": row.get("title", row["id"]), "layers_leaf_first": list(layer_list),
                    "owner_stack": bool(row.get("owner_stack"))})
    return out


def _safe_root(raw: str, ident: str) -> Path:
    root = Path(raw).resolve()
    if root == Path(root.anchor) or len(root.parts) < 3:
        raise CollectError(f"{ident}: refusing a drive-root or very shallow directory as a layer root")
    if not root.is_dir():
        raise CollectError(f"{ident}: layer root is not a directory")
    return root


def resolve_roots(roots_file: Path | None, workshop_root: Path | None, stock_root: Path | None,
                  layer_ids: set[str]) -> dict[str, Path]:
    roots: dict[str, Path] = {}
    if roots_file:
        for ident, raw in json.loads(roots_file.read_text(encoding="utf-8")).items():
            if not ident.startswith("_"):
                roots[ident] = _safe_root(raw, ident)
    if stock_root and "stock" not in roots:
        roots["stock"] = _safe_root(str(stock_root), "stock")
    if workshop_root:
        for ident in layer_ids:
            if ident not in roots and ident != "stock" and (workshop_root / ident).is_dir():
                roots[ident] = _safe_root(str(workshop_root / ident), ident)
    return roots


def normalise(path: str) -> str | None:
    """A game path as the file layer sees it: lower case, forward slashes, `.` and `..` folded; None above the root."""
    parts: list[str] = []
    for part in path.strip().replace("\\", "/").lower().split("/"):
        if part in {"", "."}:
            continue
        if part == "..":
            if not parts:
                return None
            parts.pop()
        else:
            parts.append(part)
    return "/".join(parts) or None


def _data_folder(root: Path, stock: bool) -> Path | None:
    """The layer's Data folder, spelled in any case."""
    return next((p for p in root.iterdir() if p.is_dir() and p.name.lower() == "data"), root if stock else None)


def _walk_data(root: Path, stock: bool, folder: str, suffix: str) -> dict[str, Path]:
    """lower-case logical path -> file, for every file with the suffix under the layer's Data/<folder> (case-insensitive)."""
    found: dict[str, Path] = {}
    data = _data_folder(root, stock)
    if data is None:
        return found
    for directory, subdirs, files in os.walk(data, followlinks=False):
        rel_dir = Path(directory).relative_to(data).as_posix().lower()
        if not (rel_dir == folder or rel_dir.startswith(folder + "/")):
            subdirs[:] = [d for d in subdirs if d.lower() == folder] if rel_dir == "." else []
            continue
        for name in files:
            if name.lower().endswith(suffix):
                logical = f"data/{rel_dir}/{name.lower()}"
                path = Path(directory) / name
                if path.resolve().is_relative_to(root):
                    found.setdefault(logical, path)
    return found


class LayerCache:
    def __init__(self, roots: dict[str, Path]):
        self.roots = roots
        self._files: dict[tuple[str, str], dict[str, Path]] = {}

    def _of(self, layer: str, folder: str, suffix: str) -> dict[str, Path]:
        key = (layer, folder)
        if key not in self._files:
            self._files[key] = (_walk_data(self.roots[layer], layer == "stock", folder, suffix)
                                if layer in self.roots else {})
        return self._files[key]

    def scripts(self, layer: str) -> dict[str, Path]:
        return self._of(layer, "scripts", ".lua")

    def xml(self, layer: str) -> dict[str, Path]:
        return self._of(layer, "xml", ".xml")


def effective_xml(layers_leaf_first: list[str], cache: LayerCache) -> dict[str, Path]:
    """Logical path -> winning file for the profile's XML: the leaf mod first, stock last."""
    out: dict[str, Path] = {}
    for layer in [la for la in layers_leaf_first if la != "stock"] + ["stock"]:
        for logical, path in cache.xml(layer).items():
            out.setdefault(logical, path)
    return out


def build_profile(row: dict, cache: LayerCache) -> Profile:
    missing = [layer for layer in row["layers_leaf_first"] if layer not in cache.roots]
    scripts: dict[str, ScriptFile] = {}
    order = [layer for layer in row["layers_leaf_first"] if layer != "stock"]
    if "stock" in cache.roots:
        order.append("stock")
    for layer in order:
        if layer not in cache.roots:
            continue
        for logical, path in cache.scripts(layer).items():
            scripts.setdefault(logical, ScriptFile(logical, layer, path))
    return Profile(row["id"], row["title"], row["layers_leaf_first"], row["owner_stack"], scripts, missing)


def is_complete(profile: Profile, cache: LayerCache) -> bool:
    """Whether every layer of the profile, and the stock game under it, is installed: only then do its rows describe the mod.
    A layer directory without a Data folder is a mod that is not (or no longer) downloaded."""
    return all(layer in cache.roots and _data_folder(cache.roots[layer], layer == "stock") is not None
               for layer in {*profile.layers_leaf_first, "stock"})


_NAME = re.compile(r'"name"\s*:\s*"([^"]+)"')


def layer_title(root: Path | None) -> str | None:
    """The mod's display name from its modinfo file, when present."""
    if root is None:
        return None
    for path in root.glob("*modinfo*.json"):
        try:
            match = _NAME.search(path.read_text(encoding="utf-8-sig", errors="replace"))
        except OSError:
            continue
        if match:
            return match.group(1)
    return None
