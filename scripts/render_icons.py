#!/usr/bin/env python3
"""Render data/icons/tv-cpp.svg to the PNG sizes the app and installer use.

Needs librsvg and pycairo (Debian/Ubuntu: gir1.2-rsvg-2.0 python3-gi-cairo).
Run from anywhere: scripts/render_icons.py
"""
from pathlib import Path

import cairo
import gi

gi.require_version("Rsvg", "2.0")
from gi.repository import Rsvg  # noqa: E402

ICON_DIR = Path(__file__).resolve().parent.parent / "data" / "icons"
SOURCE = ICON_DIR / "tv-cpp.svg"
SIZES = (32, 48, 64, 128, 256, 512)


def render(handle: Rsvg.Handle, size: int, out: Path) -> None:
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, size, size)
    ctx = cairo.Context(surface)
    rect = Rsvg.Rectangle()
    rect.x, rect.y, rect.width, rect.height = 0, 0, size, size
    handle.render_document(ctx, rect)
    surface.write_to_png(str(out))


def main() -> None:
    handle = Rsvg.Handle.new_from_file(str(SOURCE))
    for size in SIZES:
        name = "tv-cpp.png" if size == 512 else f"tv-cpp-{size}.png"
        render(handle, size, ICON_DIR / name)
        print(f"wrote {name}")


if __name__ == "__main__":
    main()
