#!/usr/bin/env python3
"""Render node icon SVG sources to the 128x128 PNGs the node menus and toolbox load.

Usage:
  render_node_icons.py [--src DIR] [--out DIR] [NAME ...]

Each DIR/<Name>.svg (default tools/icons/src) becomes OUT/<Name>.png (default
Gui/Resources/Images/NativeNodes), or only the named ones. Sources are drawn on a 24x24 viewBox
with stroke="currentColor", like the vendored lucide glyphs; currentColor becomes the light grey of
the native node icon set. The 24-unit box maps to the central 112 px of the canvas, and the drawn
content is then centred on its alpha bounding box.

The first rasteriser found is used: the cairosvg module, rsvg-convert, or PySide6's QtSvg.
"""
import argparse
import io
import re
import shutil
import subprocess
import sys
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from recentre_icons import off_centre, recentre  # noqa: E402

REPO = Path(__file__).resolve().parents[2]
CANVAS = 128
CONTENT = 112
ICON_GREY = "#c8c8c8"


ROOT_TAG = re.compile(r"<svg\b[^>]*>")
SOURCE_VIEWBOX = re.compile(r'\sviewBox\s*=\s*"\s*0[\s,]+0[\s,]+24[\s,]+24\s*"')


def set_attribute(tag, name, value):
    """The tag with its name attribute set; the lookbehind keeps width from matching stroke-width."""
    attr = re.compile(r'(?<![\w-])%s\s*=\s*"[^"]*"' % name)
    text = '%s="%s"' % (name, value)
    if attr.search(tag):
        return attr.sub(text, tag, count=1)
    return tag[:-1].rstrip("/").rstrip() + " " + text + (" />" if tag.endswith("/>") else ">")


def prepared_svg(path):
    """The source with currentColor resolved and its 24-unit box scaled into the canvas's content area."""
    text = Path(path).read_text().replace("currentColor", ICON_GREY)
    root = ROOT_TAG.search(text)
    if root is None:
        sys.exit("%s: no <svg> element" % path)
    tag = root.group(0)
    if not SOURCE_VIEWBOX.search(tag):
        sys.exit('%s: the <svg> element needs viewBox="0 0 24 24"' % path)
    margin = 24 * (CANVAS - CONTENT) / CONTENT / 2
    tag = set_attribute(tag, "viewBox", "%g %g %g %g" % (-margin, -margin, 24 + 2 * margin, 24 + 2 * margin))
    tag = set_attribute(tag, "width", CANVAS)
    tag = set_attribute(tag, "height", CANVAS)
    return (text[:root.start()] + tag + text[root.end():]).encode()


def rasterise_cairosvg(svg):
    import cairosvg
    return cairosvg.svg2png(bytestring=svg, output_width=CANVAS, output_height=CANVAS)


def rasterise_rsvg(svg):
    return subprocess.run(["rsvg-convert", "-w", str(CANVAS), "-h", str(CANVAS)], input=svg,
                          stdout=subprocess.PIPE, check=True).stdout


def rasterise_qt(svg):
    from PySide6.QtCore import QBuffer, QByteArray, QIODevice, Qt
    from PySide6.QtGui import QGuiApplication, QImage, QPainter
    from PySide6.QtSvg import QSvgRenderer
    if QGuiApplication.instance() is None:
        rasterise_qt.app = QGuiApplication(["render_node_icons", "-platform", "offscreen"])
    image = QImage(CANVAS, CANVAS, QImage.Format_ARGB32)
    image.fill(Qt.transparent)
    painter = QPainter(image)
    QSvgRenderer(QByteArray(svg)).render(painter)
    painter.end()
    buf = QBuffer()
    buf.open(QIODevice.WriteOnly)
    image.save(buf, "PNG")
    return bytes(buf.data())


def pick_rasteriser():
    try:
        import cairosvg  # noqa: F401
        return rasterise_cairosvg
    except (ImportError, OSError):
        pass
    if shutil.which("rsvg-convert"):
        return rasterise_rsvg
    try:
        from PySide6 import QtSvg  # noqa: F401
        return rasterise_qt
    except ImportError:
        pass
    sys.exit("no SVG rasteriser: install cairosvg (pip), rsvg-convert (librsvg) or PySide6")


def render(src, out, rasterise):
    img = Image.open(io.BytesIO(rasterise(prepared_svg(src)))).convert("RGBA")
    if img.size != (CANVAS, CANVAS):
        img = img.resize((CANVAS, CANVAS), Image.LANCZOS)
    dx, dy = off_centre(img)
    if dx > 0 or dy > 0:
        centred = recentre(img)
        if centred is not None:
            img = centred
    img.save(out, optimize=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--src", default=str(REPO / "tools" / "icons" / "src"))
    ap.add_argument("--out", default=str(REPO / "Gui" / "Resources" / "Images" / "NativeNodes"))
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    src = Path(a.src)
    sources = [src / (n if n.endswith(".svg") else n + ".svg") for n in a.names] if a.names else sorted(src.glob("*.svg"))
    missing = [str(p) for p in sources if not p.is_file()]
    if missing:
        sys.exit("missing source(s): " + ", ".join(missing))
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    rasterise = pick_rasteriser()
    for p in sources:
        render(p, out / (p.stem + ".png"), rasterise)
    print("rendered %d icon(s) with %s" % (len(sources), rasterise.__name__.replace("rasterise_", "")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
