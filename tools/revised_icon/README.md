# Revised logo

The project owner designed these SVGs on 2026-12-04. `revised-logo-transparent.svg`
is the logo; `revised-logo.svg` is its opaque-background variant. The SVGs are
the original files supplied by the owner.

Install `resvg-py==0.5.0` and run `python tools/revised_icon/export.py` to
render both variants at 1024, 512, 256, 128 and 64 pixels. The same script
renders the transparent SVG directly at 16, 24, 32, 48, 64, 128 and 256 pixels
and packages those PNGs into `revised.ico` for the Revised layer and Windows
executables. It also writes the same file to `apps/viewer/project/revised.ico`,
the game window's default icon. No system fonts are needed: the lettering is SVG
paths.
