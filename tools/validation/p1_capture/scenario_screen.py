"""Screen checks and sheets for scenario plans (tools/eaw_observation/scenario_plan.py).

    check  --response <response.json> --templates <dir> [--expect a,b] [--refuse c,d]
    cut    --response <response.json> --templates <dir> --name <screen> --rect x,y,w,h [--threshold 0.9]
    sheet  --frames <dir> --out <png> [--columns 4] [--width 480]

check matches named screens (template crops in a manifest.json directory, the format
foc_capture.py's menu templates use) against an Airtest response's client image and prints
one JSON line; exit 0 only when every expected screen matches and no refused screen does.
cut records a new template from a verified response; rect uses the 1280x720 reference
coordinates, while the manifest records the source client size. Templates hold game pixels, so the
directory must be an ignored one (refused inside a tracked folder by the caller's -Templates
rule, and never committed). sheet tiles the frames of an interval capture with their time
labels for an eye check.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from foc_capture import client_image, read, reference_client_size, stage_fraction  # noqa: E402


def match(response: Path, templates: Path, names: list[str]) -> dict:
    manifest = read(templates / "manifest.json")
    scores = {}
    for name in names:
        if name.startswith("_") or name not in manifest:
            raise ValueError(f"screen {name!r} has no template in {templates / 'manifest.json'}")
        fraction, threshold, _, _ = stage_fraction(response, templates, name)
        scores[name] = {"fraction": round(fraction, 3), "threshold": threshold,
                        "match": bool(math.isfinite(fraction) and fraction >= threshold)}
    return scores


def image_scores(image: Path, templates: Path, names: list[str]) -> dict:
    """Score named screens on a plain 1280x720 client frame (an interval-capture frame, no Airtest response)."""
    import numpy as np
    from PIL import Image

    from foc_capture import template_rect

    manifest = read(templates / "manifest.json")
    scores = {}
    with Image.open(image) as frame:
        screen = frame.convert("RGB")
    expected_size = screen.size
    from foc_capture import CLIENT_SIZES
    if expected_size not in CLIENT_SIZES:
        raise ValueError(f"unsupported FoC client size {expected_size}")
    if screen.size != expected_size:
        raise ValueError(f"frame {image} is {screen.size}, not the {expected_size} client")
    if expected_size != (1280, 720):
        screen = screen.resize((1280, 720), Image.Resampling.LANCZOS)
    for name in names:
        if name.startswith("_") or name not in manifest:
            raise ValueError(f"screen {name!r} has no template in {templates / 'manifest.json'}")
        entry = manifest[name]
        x, y, width, height = template_rect(manifest, entry, expected_size)
        with Image.open(templates / entry["file"]) as template:
            expected = np.asarray(template.convert("RGB"), dtype=np.int16)
        area = np.asarray(screen.crop((x, y, x + width, y + height)), dtype=np.int16)
        fraction = float(np.mean(np.max(np.abs(area - expected), axis=2) <= 32))
        threshold = entry.get("threshold", .9)
        scores[name] = {"fraction": round(fraction, 3), "threshold": threshold, "match": fraction >= threshold}
    return scores


def check(response: Path, templates: Path, expect: list[str], refuse: list[str]) -> dict:
    scores = match(response, templates, expect + refuse)
    missing = [n for n in expect if not scores[n]["match"]]
    present = [n for n in refuse if scores[n]["match"]]
    return {"ok": not missing and not present, "missing": missing, "refused": present, "scores": scores,
            "response": str(response)}


def cut(response: Path, templates: Path, name: str, rect: list[int], threshold: float) -> dict:
    x, y, width, height = rect
    if not (0 <= x < x + width <= 1280 and 0 <= y < y + height <= 720):
        raise ValueError("rect must lie inside the 1280x720 client")
    templates.mkdir(parents=True, exist_ok=True)
    manifest_path = templates / "manifest.json"
    source_size = reference_client_size(response)
    manifest = read(manifest_path) if manifest_path.exists() else {
        "_geometry": {"coordinate_space": "client", "size": [1280, 720],
                      "source_size": list(source_size)}}
    if manifest.get("_geometry", {}).get("coordinate_space") != "client":
        raise ValueError("cut writes only client-geometry template manifests")
    if tuple(manifest["_geometry"].get("source_size", [1280, 720])) != source_size:
        raise ValueError("template source size differs from observed client size")
    with client_image(response) as screen:
        crop = screen.crop((x, y, x + width, y + height))
        crop.save(templates / f"{name}.png")
        source = hashlib.sha256(screen.tobytes()).hexdigest()
    manifest[name] = {"file": f"{name}.png", "rect": rect, "threshold": threshold, "source_sha256": source}
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return {"name": name, "rect": rect, "threshold": threshold, "templates": str(templates)}


def sheet(frames: Path, out: Path, columns: int, width: int) -> dict:
    from PIL import Image, ImageDraw

    index = read(frames / "frames.json")
    tiles = []
    for entry in index["frames"]:
        with Image.open(frames / entry["file"]) as image:
            tile = image.convert("RGB")
            tile = tile.resize((width, max(1, round(tile.height * width / tile.width))))
            tiles.append((f"t={entry['t']:.1f}s  {entry['file']}", tile))
    if not tiles:
        raise ValueError("no frames to tile")
    label = 18
    height = tiles[0][1].height + label
    rows = math.ceil(len(tiles) / columns)
    canvas = Image.new("RGB", (columns * width, rows * height), "black")
    draw = ImageDraw.Draw(canvas)
    for position, (text, tile) in enumerate(tiles):
        x, y = (position % columns) * width, (position // columns) * height
        canvas.paste(tile, (x, y + label))
        draw.text((x + 4, y + 3), text, fill="yellow")
    out.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(out)
    return {"sheet": str(out), "frames": len(tiles)}


def names(value: str) -> list[str]:
    return [n for n in (value or "").split(",") if n]


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    one = sub.add_parser("check")
    one.add_argument("--response", type=Path, required=True)
    one.add_argument("--templates", type=Path, required=True)
    one.add_argument("--expect", default="")
    one.add_argument("--refuse", default="")
    image = sub.add_parser("check-image")
    image.add_argument("--image", type=Path, required=True)
    image.add_argument("--templates", type=Path, required=True)
    image.add_argument("--refuse", required=True)
    two = sub.add_parser("cut")
    two.add_argument("--response", type=Path, required=True)
    two.add_argument("--templates", type=Path, required=True)
    two.add_argument("--name", required=True)
    two.add_argument("--rect", required=True)
    two.add_argument("--threshold", type=float, default=0.9)
    three = sub.add_parser("sheet")
    three.add_argument("--frames", type=Path, required=True)
    three.add_argument("--out", type=Path, required=True)
    three.add_argument("--columns", type=int, default=4)
    three.add_argument("--width", type=int, default=480)
    args = parser.parse_args(argv)
    try:
        if args.command == "check":
            result = check(args.response, args.templates, names(args.expect), names(args.refuse))
            print(json.dumps(result, sort_keys=True))
            return 0 if result["ok"] else 3
        if args.command == "check-image":
            scores = image_scores(args.image, args.templates, names(args.refuse))
            present = [n for n, v in scores.items() if v["match"]]
            print(json.dumps({"ok": not present, "refused": present, "scores": scores, "image": str(args.image)}, sort_keys=True))
            return 0 if not present else 3
        if args.command == "cut":
            rect = [int(v) for v in args.rect.split(",")]
            if len(rect) != 4:
                raise ValueError("--rect is x,y,w,h")
            print(json.dumps(cut(args.response, args.templates, args.name, rect, args.threshold)))
            return 0
        print(json.dumps(sheet(args.frames, args.out, args.columns, args.width)))
        return 0
    except (OSError, ValueError, KeyError) as error:
        print(json.dumps({"ok": False, "error": str(error)}))
        return 2


if __name__ == "__main__":
    sys.exit(main())
