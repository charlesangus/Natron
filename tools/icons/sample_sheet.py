#!/usr/bin/env python3
"""Render sample sheets comparing node icon PNGs with their SVG redraws.

Usage:
  sample_sheet.py [--out DIR] [--icons DIR] [NAME ...]

For each NAME (default: the accent-style samples) the old PNG is taken from the icon
directory if it is still there, else from git: HEAD, or the parent of the last commit
that touched it. The new SVG is drawn the way the node graph draws it through ThemedIcon:
lines in white or black, whichever contrasts better with the cell's background by the
rule node labels use, at the theme stroke weight; when disabled, lines and accents are
blended 40% of the way from that background.

Writes, into DIR:
  sheet-<20|40>px-enabled.png     every background
  sheet-<20|40>px-disabled.png    every background
  sheet-128px-<n>.png             the plugin-icon frame, the default node colour and the
                                  icon's own category colour, enabled and disabled

Needs PySide6 with QtSvg.
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

from PySide6.QtCore import QByteArray, QRectF, QSize, Qt
from PySide6.QtGui import QColor, QFont, QIcon, QImage, QPainter, QPixmap
from PySide6.QtSvg import QSvgRenderer
from PySide6.QtWidgets import QApplication

REPO = Path(__file__).resolve().parents[2]
ICON_DIR = REPO / "Gui" / "Resources" / "Images" / "NativeNodes"

# Mirrors Engine/Settings.cpp defaults and Gui/ThemedIcon.cpp; keep in step with them.
LIGHT_LINE = QColor(255, 255, 255)
DARK_LINE = QColor(0, 0, 0)
DARK_LINE_ABOVE_LUMINANCE = 0.179
ACCENTS = ["#ff2a3d", "#14a02a", "#2b86ff"]
STROKE_WIDTH = 1.5
STROKE_HOLD_SIZE = 18
MAX_STROKE_WIDTH = 2.5

BACKGROUNDS = [
    ("Icon frame", (50 / 255, 50 / 255, 50 / 255)),
    ("Default node", (0.7, 0.7, 0.7)),
    ("Writer", (0.75, 0.75, 0.0)),
    ("Generator", (0.3, 0.5, 0.2)),
    ("Color", (0.48, 0.66, 1.0)),
    ("Filter", (0.8, 0.5, 0.3)),
    ("Transform", (0.7, 0.3, 0.1)),
    ("Time", (0.7, 0.65, 0.35)),
    ("Draw", (0.75, 0.75, 0.75)),
    ("Keyer", (0.0, 1.0, 0.0)),
    ("Channel", (0.6, 0.24, 0.39)),
    ("Merge", (0.3, 0.37, 0.776)),
    ("Views", (0.5, 0.9, 0.7)),
    ("Deep", (0.0, 0.0, 0.38)),
    ("3D", (0.5, 0.2, 0.6)),
    ("USD", (0.2, 0.55, 0.55)),
    ("VDB", (0.42, 0.49, 0.56)),
]

SAMPLES = [
    ("Blur", "Filter"),
    ("IBlur", "Filter"),
    ("TimeBlur", "Time"),
    ("Grade", "Color"),
    ("Saturation", "Color"),
    ("HueCorrect", "Color"),
    ("ColorWheel", "Generator"),
    ("Keyer", "Keyer"),
    ("ScreenKeyer", "Keyer"),
    ("RawDemosaic", "Filter"),
    ("NeuralDenoise", "Filter"),
    ("Merge", "Merge"),
    ("Premult", "Merge"),
    ("Transform", "Transform"),
]

PAD = 4
PAIR_GAP = 10
LABEL_W = 150


def blend40(base, over):
    def mix(b, o):
        return round(b * 0.6 + o * 0.4)
    return QColor(mix(base.red(), over.red()), mix(base.green(), over.green()), mix(base.blue(), over.blue()))


def srgb_to_linear(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def relative_luminance(color):
    return (0.2126 * srgb_to_linear(color.redF()) + 0.7152 * srgb_to_linear(color.greenF())
            + 0.0722 * srgb_to_linear(color.blueF()))


def contrasting_line_color(background):
    return DARK_LINE if relative_luminance(background) > DARK_LINE_ABOVE_LUMINANCE else LIGHT_LINE


def stroke_width_for(size):
    if size <= 0 or size >= STROKE_HOLD_SIZE:
        return STROKE_WIDTH
    return min(MAX_STROKE_WIDTH, STROKE_WIDTH * STROKE_HOLD_SIZE / size)


def themed_svg(data, size, disabled, background):
    out = data
    color = contrasting_line_color(background)
    if disabled:
        color = blend40(background, color)
        for accent in ACCENTS:
            out = out.replace(accent.encode(), blend40(background, QColor(accent)).name().encode())
    out = out.replace(b"currentColor", color.name().encode())
    width = ("%g" % stroke_width_for(size)).encode()
    return out.replace(b'stroke-width="2"', b'stroke-width="' + width + b'"')


def render_svg(data, size, disabled, background):
    img = QImage(size, size, QImage.Format_ARGB32_Premultiplied)
    img.fill(Qt.transparent)
    renderer = QSvgRenderer(QByteArray(themed_svg(data, size, disabled, background)))
    p = QPainter(img)
    renderer.render(p, QRectF(0, 0, size, size))
    p.end()
    return img


def render_png(data, size, disabled):
    src = QImage.fromData(data)
    if src.isNull():
        return None
    pix = QPixmap.fromImage(src.scaled(size, size, Qt.KeepAspectRatio, Qt.SmoothTransformation))
    if disabled:
        pix = QIcon(pix).pixmap(QSize(size, size), QIcon.Disabled)
    return pix.toImage()


def git(*args):
    return subprocess.run(["git", "-C", str(REPO)] + list(args), capture_output=True)


def old_png(icon_dir, name):
    path = icon_dir / (name + ".png")
    if path.exists():
        return path.read_bytes()
    rel = path.relative_to(REPO).as_posix()
    shown = git("show", "HEAD:" + rel)
    if shown.returncode == 0:
        return shown.stdout
    last = git("log", "-1", "--format=%H", "--", rel).stdout.decode().strip()
    if last:
        shown = git("show", last + "^:" + rel)
        if shown.returncode == 0:
            return shown.stdout
    return None


class Icon:
    def __init__(self, name, category, icon_dir):
        self.name = name
        self.category = category
        self.svg = (icon_dir / (name + ".svg")).read_bytes()
        self.png = old_png(icon_dir, name)
        self._cache = {}

    def image(self, kind, size, disabled, background):
        key = (kind, size, disabled, background.name() if kind == "new" else None)
        if key not in self._cache:
            if kind == "new":
                self._cache[key] = render_svg(self.svg, size, disabled, background)
            else:
                self._cache[key] = render_png(self.png, size, disabled) if self.png else None
        return self._cache[key]


def bg_color(name):
    return QColor.fromRgbF(*dict(BACKGROUNDS)[name])


def font(px, bold=False):
    f = QFont("DejaVu Sans")
    f.setPixelSize(px)
    f.setBold(bold)
    return f


def draw_cell(p, x, y, cell, color, img):
    p.fillRect(x, y, cell, cell, color)
    if img is None:
        p.setPen(QColor(255, 0, 255))
        p.drawLine(x, y, x + cell, y + cell)
        return
    p.drawImage(x + (cell - img.width()) // 2, y + (cell - img.height()) // 2, img)


def matrix_sheet(icons, size, rows, title, out):
    """Columns are icons (old, new); rows are (background, disabled) pairs."""
    cell = size + 2 * PAD
    pair_w = 2 * cell + PAIR_GAP
    header_h = 120
    title_h = 30
    width = LABEL_W + len(icons) * pair_w + header_h
    height = title_h + header_h + len(rows) * (cell + 2) + PAD
    sheet = QImage(width, height, QImage.Format_ARGB32_Premultiplied)
    sheet.fill(QColor(24, 24, 24))
    p = QPainter(sheet)
    p.setPen(QColor(230, 230, 230))
    p.setFont(font(16, True))
    p.drawText(PAD, 0, width, title_h, Qt.AlignVCenter, title)
    for i, icon in enumerate(icons):
        x = LABEL_W + i * pair_w
        p.save()
        p.translate(x + cell, title_h + header_h - 22)
        p.rotate(-50)
        p.setFont(font(13, True))
        p.setPen(QColor(230, 230, 230))
        p.drawText(0, 0, icon.name)
        p.restore()
        p.setFont(font(10))
        p.setPen(QColor(150, 150, 150))
        p.drawText(x, title_h + header_h - 16, cell, 14, Qt.AlignCenter, "old")
        p.drawText(x + cell, title_h + header_h - 16, cell, 14, Qt.AlignCenter, "new")
    for r, (bg, disabled) in enumerate(rows):
        y = title_h + header_h + r * (cell + 2)
        p.setFont(font(12))
        p.setPen(QColor(200, 200, 200) if not disabled else QColor(140, 140, 140))
        p.drawText(PAD, y, LABEL_W - 2 * PAD, cell, Qt.AlignVCenter | Qt.AlignRight,
                   bg + (" (disabled)" if disabled else ""))
        for i, icon in enumerate(icons):
            x = LABEL_W + i * pair_w
            draw_cell(p, x, y, cell, bg_color(bg), icon.image("old", size, disabled, bg_color(bg)))
            draw_cell(p, x + cell, y, cell, bg_color(bg), icon.image("new", size, disabled, bg_color(bg)))
    p.end()
    sheet.save(str(out))
    print(out)


def large_sheet(icons, size, title, out):
    """Rows are icons; columns are three backgrounds, each enabled and disabled, old beside new."""
    cell = size + 2 * PAD
    pair_w = 2 * cell + PAIR_GAP
    title_h = 30
    header_h = 40
    groups = [(bg, dis) for bg in ("Icon frame", "Default node", None) for dis in (False, True)]
    width = LABEL_W + len(groups) * pair_w + PAD
    height = title_h + header_h + len(icons) * (cell + 6) + PAD
    sheet = QImage(width, height, QImage.Format_ARGB32_Premultiplied)
    sheet.fill(QColor(24, 24, 24))
    p = QPainter(sheet)
    p.setPen(QColor(230, 230, 230))
    p.setFont(font(16, True))
    p.drawText(PAD, 0, width, title_h, Qt.AlignVCenter, title)
    for g, (bg, dis) in enumerate(groups):
        x = LABEL_W + g * pair_w
        p.setFont(font(12, True))
        p.setPen(QColor(230, 230, 230))
        label = (bg or "Own category") + (" (disabled)" if dis else "")
        p.drawText(x, title_h, pair_w - PAIR_GAP, 20, Qt.AlignCenter, label)
        p.setFont(font(10))
        p.setPen(QColor(150, 150, 150))
        p.drawText(x, title_h + 20, cell, 16, Qt.AlignCenter, "old")
        p.drawText(x + cell, title_h + 20, cell, 16, Qt.AlignCenter, "new")
    for r, icon in enumerate(icons):
        y = title_h + header_h + r * (cell + 6)
        p.setFont(font(13, True))
        p.setPen(QColor(230, 230, 230))
        p.drawText(PAD, y, LABEL_W - 2 * PAD, cell, Qt.AlignVCenter | Qt.AlignRight,
                   "%s\n(%s)" % (icon.name, icon.category))
        for g, (bg, dis) in enumerate(groups):
            x = LABEL_W + g * pair_w
            color = bg_color(bg or icon.category)
            draw_cell(p, x, y, cell, color, icon.image("old", size, dis, color))
            draw_cell(p, x + cell, y, cell, color, icon.image("new", size, dis, color))
    p.end()
    sheet.save(str(out))
    print(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=str(REPO / "build" / "icon-sheet"))
    ap.add_argument("--icons", default=str(ICON_DIR))
    ap.add_argument("names", nargs="*")
    args = ap.parse_args()

    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    app = QApplication(sys.argv[:1])  # noqa: F841

    categories = dict(SAMPLES)
    names = args.names or [n for n, _ in SAMPLES]
    icon_dir = Path(args.icons).resolve()
    icons = [Icon(n, categories.get(n, "Default node"), icon_dir) for n in names]
    for icon in icons:
        if icon.png is None:
            print("%s: no old PNG found" % icon.name, file=sys.stderr)

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    for size in (20, 40):
        for dis, tag in ((False, "enabled"), (True, "disabled")):
            rows = [(bg, dis) for bg, _ in BACKGROUNDS]
            matrix_sheet(icons, size, rows, "%d px, %s: old | new on each node colour" % (size, tag),
                         out / ("sheet-%dpx-%s.png" % (size, tag)))
    per_sheet = 5
    for n in range(0, len(icons), per_sheet):
        large_sheet(icons[n:n + per_sheet], 128, "128 px (%d of %d)" % (n // per_sheet + 1,
                    (len(icons) + per_sheet - 1) // per_sheet),
                    out / ("sheet-128px-%d.png" % (n // per_sheet + 1)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
