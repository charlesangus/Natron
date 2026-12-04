#!/usr/bin/env python3
"""Centre the visible content of icon PNGs on their canvas.

Usage:
  recentre_icons.py DIR                  rewrite PNGs in place
  recentre_icons.py --check DIR          list icons more than 1 px off-centre; exit 1 if any
  recentre_icons.py --contact OUT.png DIR [NAME ...]
                                         write a contact image of DIR's icons (or the named ones)
"""
import argparse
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
    "Crop.png",
    "EdgeDetect.png",
    "EdgeExtend.png",
    "ErodeDilate.png",
    "IErodeDilate.png",
    "Mirror.png",
})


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
    return sorted(p for p in Path(directory).glob("*.png") if p.name not in SKIP_ICONS)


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


def png_off_centre(path):
    w, h, rows = png_alpha_plane(path)
    cols = [x for x in range(w) if any(r[x] > ALPHA_THRESHOLD for r in rows)]
    ys = [y for y, r in enumerate(rows) if any(v > ALPHA_THRESHOLD for v in r)]
    if not cols:
        return 0, 0
    return abs(cols[0] - (w - 1 - cols[-1])) / 2, abs(ys[0] - (h - 1 - ys[-1])) / 2


def run_check(directory):
    bad = 0
    for p in pngs(directory):
        dx, dy = png_off_centre(p)
        if dx > 1 or dy > 1:
            print(f"{p.name}: off-centre by {dx:g} px horizontally, {dy:g} px vertically")
            bad += 1
    return 1 if bad else 0


def run_rewrite(directory):
    changed = 0
    for p in pngs(directory):
        img = load(p)
        dx, dy = off_centre(img)
        if dx <= 1 and dy <= 1:
            continue
        out = recentre(img)
        if out is None:
            print(f"{p.name}: cannot recentre this PNG layout")
            continue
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
