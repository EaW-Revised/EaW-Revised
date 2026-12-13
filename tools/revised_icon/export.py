"""Export the owner's SVGs using resvg-py 0.5.0."""

from io import BytesIO
from pathlib import Path
import struct

import resvg_py

ROOT = Path(__file__).resolve().parent
PNG_SIZES = (1024, 512, 256, 128, 64)
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)


def render(name: str, size: int) -> bytes:
    return resvg_py.svg_to_bytes(svg_path=str(ROOT / f"{name}.svg"), width=size, height=size)


def main() -> None:
    for name in ("revised-logo", "revised-logo-transparent"):
        for size in PNG_SIZES:
            (ROOT / f"{name}-{size}.png").write_bytes(render(name, size))

    # Each ICO entry is an independently rendered PNG, including 24 and 48 px.
    images = [render("revised-logo-transparent", size) for size in ICO_SIZES]
    data = BytesIO()
    data.write(struct.pack("<HHH", 0, 1, len(images)))
    offset = 6 + 16 * len(images)
    for size, image in zip(ICO_SIZES, images):
        dimension = size % 256
        data.write(struct.pack("<BBBBHHII", dimension, dimension, 0, 0, 1, 32, len(image), offset))
        offset += len(image)
    for image in images:
        data.write(image)
    (ROOT / "revised.ico").write_bytes(data.getvalue())
    # The game window shows the logo before any layer is mounted, so the viewer project carries a copy.
    (ROOT.parents[1] / "apps/viewer/project/revised.ico").write_bytes(data.getvalue())


if __name__ == "__main__":
    main()
