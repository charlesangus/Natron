#!/usr/bin/env python3
"""Centre the visible content of icon PNGs on their canvas.

Usage:
  recentre_icons.py DIR                  rewrite PNGs in place
  recentre_icons.py --check DIR          list icons more than 1 px off-centre; exit 1 if any
  recentre_icons.py --contact OUT.png DIR [NAME ...]
                                         write a contact image of DIR's icons (or the named ones)
"""
import argparse
import sys
from pathlib import Path

from PIL import Image, ImageDraw

ALPHA_THRESHOLD = 8


def alpha_of(img):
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
    return abs(m[0] - m[2]), abs(m[1] - m[3])


def blank_value(img):
    """Pixel value meaning fully transparent in the image's own mode."""
    if img.mode in ("RGBA", "LA"):
        return (0,) * len(img.getbands())
    trns = img.info.get("transparency")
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
        return img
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
    return img


def pngs(directory):
    return sorted(Path(directory).glob("*.png"))


def run_check(directory):
    bad = 0
    for p in pngs(directory):
        dx, dy = off_centre(load(p))
        if dx > 1 or dy > 1:
            print(f"{p.name}: off-centre by {dx} px horizontally, {dy} px vertically")
            bad += 1
    return 1 if bad else 0


def run_rewrite(directory):
    changed = 0
    for p in pngs(directory):
        img = load(p)
        dx, dy = off_centre(img)
        if dx <= 1 and dy <= 1:
            continue
        recentre(img).save(p, optimize=True)
        changed += 1
    print(f"rewrote {changed} icon(s)")
    return 0


def run_contact(out, directory, names):
    files = [Path(directory) / (n if n.endswith(".png") else n + ".png") for n in names] if names else pngs(directory)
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
