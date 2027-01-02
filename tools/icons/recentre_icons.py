#!/usr/bin/env python3
"""Centre the visible content of icon PNGs on their canvas.

Usage:
  recentre_icons.py DIR                  rewrite PNGs in place
  recentre_icons.py --check DIR          list icons more than 1 px (PNG) or 1 viewBox unit (SVG) off-centre;
                                         exit 1 if any. SVGs are rasterised with PySide6 and never rewritten.
  recentre_icons.py --contact OUT.png DIR [NAME ...]
                                         write a contact image of DIR's icons (or the named ones)
"""
import argparse
import os
import struct
import sys
import zlib
from pathlib import Path

try:
    from PIL import Image, ImageDraw
except ImportError:
    Image = ImageDraw = None

ALPHA_THRESHOLD = 8

# Icons whose artwork is off-centre on purpose (edge-anchored shapes, overshooting crop marks, a mirror axis
# that must stay on the canvas centre); both rewrite and --check leave them as drawn.
SKIP_ICONS = frozenset({
    "Crop",
    "EdgeDetect",
    "EdgePush",
    "ErodeDilate",
    "IErodeDilate",
    "Mirror",
})

# Icons whose artwork is a subject above a full-width strip. The strip fills the canvas, so the whole
# bounding box is centred while the subject sits to one side; the subject is centred on its own as well.
SUBJECT_OVER_STRIP = frozenset({
    "IBlur",
    "IDefocus",
})
STRIP_WIDTH_FRACTION = 0.8

# SVG sources are drawn in a 24-unit box; rastering at 8 px per unit keeps the 1 px rule meaningful as 1 unit.
SVG_BOX_UNITS = 24
SVG_PX_PER_UNIT = 8


def alpha_of(img):
    plane = getattr(img, "decoded_alpha", None)
    if plane is not None:
        return plane
    return img.convert("RGBA").getchannel("A")


def content_box(img):
    return alpha_of(img).point(lambda a: 255 if a > ALPHA_THRESHOLD else 0).getbbox()


def margins(img):
    box = content_box(img)
    if box is None:
        return None
    w, h = img.size
    return box[0], box[1], w - box[2], h - box[3]


def off_centre(img):
    m = margins(img)
    if m is None:
        return 0, 0
    return abs(m[0] - m[2]) / 2, abs(m[1] - m[3]) / 2


def strip_top(img):
    """First row of the full-width strip at the bottom of the content, or None."""
    box = content_box(img)
    if box is None:
        return None
    px = alpha_of(img).load()
    w = img.width
    top = None
    for y in range(box[3] - 1, box[1] - 1, -1):
        n = sum(1 for x in range(w) if px[x, y] > ALPHA_THRESHOLD)
        if n >= STRIP_WIDTH_FRACTION * w:
            top = y
        elif top is not None:
            break
    return top


def subject_box(img):
    """Bounding box of the content above the strip, or None when the icon has no strip."""
    top = strip_top(img)
    if top is None or top == 0:
        return None
    return content_box(img.crop((0, 0, img.width, top)))


def centre_subject(img):
    """Shift the part above the strip horizontally so its bounding box is centred; the strip stays put."""
    box = subject_box(img)
    fill = blank_value(img)
    if box is None or fill is None:
        return img
    top = strip_top(img)
    shift = (img.width - (box[2] - box[0])) // 2 - box[0]
    if shift == 0:
        return img
    out = img.copy()
    out.paste(Image.new(img.mode, (img.width, top), fill), (0, 0))
    out.paste(img.crop((box[0], 0, box[2], top)), (box[0] + shift, 0))
    return out


def blank_value(img):
    """Pixel value meaning fully transparent in the image's own mode."""
    if img.mode in ("RGBA", "LA"):
        return (0,) * len(img.getbands())
    trns = img.info.get("transparency")
    if img.mode == "P" and isinstance(trns, int):
        return trns
    if img.mode == "P" and isinstance(trns, bytes):
        for i, a in enumerate(trns):
            if a == 0:
                return i
    if img.mode == "L" and isinstance(trns, int):
        return trns
    return None


def recentre(img):
    box = content_box(img)
    fill = blank_value(img)
    if box is None or fill is None:
        return None
    w, h = img.size
    cw, ch = box[2] - box[0], box[3] - box[1]
    out = Image.new(img.mode, (w, h), fill)
    if img.mode == "P":
        out.putpalette(img.getpalette())
    out.info.update(img.info)
    out.paste(img.crop(box), ((w - cw) // 2, (h - ch) // 2))
    return out


def load(path):
    img = Image.open(path)
    img.load()
    try:
        w, h, rows = png_alpha_plane(path)
        img.decoded_alpha = Image.frombytes("L", (w, h), b"".join(bytes(r) for r in rows))
    except (ValueError, struct.error, zlib.error):
        pass
    return img


def pngs(directory):
    return sorted(p for p in Path(directory).glob("*.png") if p.stem not in SKIP_ICONS)


def svgs(directory):
    return sorted(p for p in Path(directory).glob("*.svg") if p.stem not in SKIP_ICONS)


def svg_alpha_plane(path):
    """Rasterise an SVG to (width, height, rows of alpha bytes) at SVG_PX_PER_UNIT pixels per viewBox unit."""
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    from PySide6.QtCore import Qt
    from PySide6.QtGui import QImage, QPainter
    from PySide6.QtSvg import QSvgRenderer

    renderer = QSvgRenderer(str(path))
    if not renderer.isValid():
        raise ValueError("not a valid SVG")
    box = renderer.viewBoxF()
    if abs(box.width() - SVG_BOX_UNITS) > 1e-6 or abs(box.height() - SVG_BOX_UNITS) > 1e-6:
        raise ValueError(f"viewBox is {box.width():g}x{box.height():g}, expected {SVG_BOX_UNITS}x{SVG_BOX_UNITS}")
    size = SVG_BOX_UNITS * SVG_PX_PER_UNIT
    img = QImage(size, size, QImage.Format_ARGB32)
    img.fill(Qt.transparent)
    painter = QPainter(img)
    renderer.render(painter)
    painter.end()
    raw = bytes(img.constBits())
    stride = img.bytesPerLine()
    return size, size, [raw[y * stride + 3:y * stride + stride:4] for y in range(size)]


CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}


def png_alpha_plane(path):
    """Decode a non-interlaced PNG of 8 bits or fewer per sample to (width, height, rows of alpha bytes) with the stdlib only."""
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, trns, hdr = 8, [], b"", None
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + n]
        pos += 12 + n
        if kind == b"IHDR":
            hdr = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat.append(body)
        elif kind == b"tRNS":
            trns = body
    w, h, depth, ctype, _, _, interlace = hdr
    if depth not in (1, 2, 4, 8) or interlace or ctype not in CHANNELS or (depth < 8 and ctype not in (0, 3)):
        raise ValueError(f"unsupported PNG layout (depth {depth}, colour type {ctype}, interlace {interlace})")
    channels = CHANNELS[ctype]
    bpp = max(1, channels * depth // 8)
    stride = (w * channels * depth + 7) // 8
    raw = zlib.decompress(b"".join(idat))
    prev = bytearray(stride)
    alpha_rows = []
    for y in range(h):
        base = y * (stride + 1)
        ft = raw[base]
        cur = bytearray(raw[base + 1:base + 1 + stride])
        for i in range(stride):
            a = cur[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if ft == 1:
                cur[i] = (cur[i] + a) & 255
            elif ft == 2:
                cur[i] = (cur[i] + b) & 255
            elif ft == 3:
                cur[i] = (cur[i] + ((a + b) >> 1)) & 255
            elif ft == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                cur[i] = (cur[i] + pred) & 255
        prev = cur
        if depth < 8:
            mask = (1 << depth) - 1
            per = 8 // depth
            cur = bytearray((cur[x // per] >> (8 - depth * (x % per + 1))) & mask for x in range(w))
        if ctype == 6:
            alpha_rows.append(cur[3::4])
        elif ctype == 4:
            alpha_rows.append(cur[1::2])
        elif ctype == 3:
            alpha_rows.append(bytes(trns[v] if v < len(trns) else 255 for v in cur))
        elif ctype == 0 and len(trns) == 2:
            key = struct.unpack(">H", trns)[0] & 255 if depth == 8 else struct.unpack(">H", trns)[0]
            alpha_rows.append(bytes(0 if v == key else 255 for v in cur))
        elif ctype == 2 and len(trns) == 6:
            key = tuple(struct.unpack(">3H", trns))
            alpha_rows.append(bytes(0 if tuple(cur[i:i + 3]) == key else 255 for i in range(0, w * 3, 3)))
        else:
            alpha_rows.append(b"\xff" * w)
    return w, h, alpha_rows


def rows_off_centre(w, h, rows):
    cols = [x for x in range(w) if any(r[x] > ALPHA_THRESHOLD for r in rows)]
    ys = [y for y, r in enumerate(rows) if any(v > ALPHA_THRESHOLD for v in r)]
    if not cols:
        return 0, 0
    return abs(cols[0] - (w - 1 - cols[-1])) / 2, abs(ys[0] - (h - 1 - ys[-1])) / 2


def rows_subject_off_centre(w, h, rows):
    """Horizontal offset of the content above a full-width bottom strip."""
    widths = [sum(1 for v in r if v > ALPHA_THRESHOLD) for r in rows]
    used = [y for y, n in enumerate(widths) if n]
    if not used:
        return 0
    top = None
    for y in range(used[-1], used[0] - 1, -1):
        if widths[y] >= STRIP_WIDTH_FRACTION * w:
            top = y
        elif top is not None:
            break
    if not top:
        return 0
    cols = [x for x in range(w) if any(rows[y][x] > ALPHA_THRESHOLD for y in range(top))]
    return abs(cols[0] - (w - 1 - cols[-1])) / 2 if cols else 0


def run_check(directory):
    bad = 0
    files = pngs(directory) + svgs(directory)
    if any(p.suffix == ".svg" for p in files):
        try:
            import PySide6.QtSvg  # noqa: F401
        except ImportError as e:
            print(f"checking SVG icons needs PySide6 with QtSvg in {sys.executable}: {e}")
            return 1
    for p in files:
        try:
            w, h, rows = svg_alpha_plane(p) if p.suffix == ".svg" else png_alpha_plane(p)
        except (ValueError, struct.error, zlib.error, OSError) as e:
            print(f"{p.name}: {e}")
            bad += 1
            continue
        unit, unit_name = (SVG_PX_PER_UNIT, "unit") if p.suffix == ".svg" else (1, "px")
        dx, dy = (v / unit for v in rows_off_centre(w, h, rows))
        if dx > 1 or dy > 1:
            print(f"{p.name}: off-centre by {dx:g} {unit_name} horizontally, {dy:g} {unit_name} vertically")
            bad += 1
            continue
        if p.stem in SUBJECT_OVER_STRIP:
            sub = rows_subject_off_centre(w, h, rows) / unit
            if sub > 1:
                print(f"{p.name}: subject above the strip is off-centre by {sub:g} {unit_name} horizontally")
                bad += 1
    return 1 if bad else 0


def run_rewrite(directory):
    changed = 0
    for p in pngs(directory):
        img = load(p)
        dx, dy = off_centre(img)
        wants_subject = p.stem in SUBJECT_OVER_STRIP and subject_box(img) is not None and abs(
            (subject_box(img)[0] + subject_box(img)[2]) / 2 - img.width / 2) > 1
        if dx <= 1 and dy <= 1 and not wants_subject:
            continue
        out = recentre(img) if (dx > 1 or dy > 1) else img
        if out is None:
            print(f"{p.name}: cannot recentre this PNG layout")
            continue
        if wants_subject:
            out = centre_subject(out)
        out.save(p, optimize=True)
        changed += 1
    print(f"rewrote {changed} icon(s)")
    return 0


def run_contact(out, directory, names):
    files = [Path(directory) / (n if n.endswith(".png") else n + ".png") for n in names] if names else sorted(Path(directory).glob("*.png"))
    icons = [load(p) for p in files]
    cell = max(max(i.size) for i in icons) + 16
    label_h = 14
    cols = min(len(icons), 6)
    rows = (len(icons) + cols - 1) // cols
    sheet = Image.new("RGBA", (cols * cell, rows * (cell + label_h)), (70, 70, 70, 255))
    draw = ImageDraw.Draw(sheet)
    for n, (p, img) in enumerate(zip(files, icons)):
        x, y = (n % cols) * cell, (n // cols) * (cell + label_h)
        ox, oy = x + (cell - img.width) // 2, y + (cell - img.height) // 2
        draw.rectangle([ox - 1, oy - 1, ox + img.width, oy + img.height], outline=(120, 120, 120, 255))
        draw.line([x + cell // 2, y, x + cell // 2, y + cell], fill=(200, 60, 60, 120))
        draw.line([x, y + cell // 2, x + cell, y + cell // 2], fill=(200, 60, 60, 120))
        sheet.alpha_composite(img.convert("RGBA"), (ox, oy))
        draw.text((x + 4, y + cell), p.stem, fill=(255, 255, 255, 255))
    Path(out).parent.mkdir(parents=True, exist_ok=True)
    sheet.save(out)
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--contact", metavar="OUT")
    ap.add_argument("directory")
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    if a.contact:
        return run_contact(a.contact, a.directory, a.names)
    if a.check:
        return run_check(a.directory)
    return run_rewrite(a.directory)


if __name__ == "__main__":
    sys.exit(main())
