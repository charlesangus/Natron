"""Lockups, masters and presentation boards.

  brand.py            every mark in MARKS
  brand.py <name>...  only those

For each mark it writes <name>-lockup.svg and <name>-lockup-stacked.svg beside
the concept, and an icon sheet and a brand board under build/branding/logo/brand.
For the selected mark it also writes the masters: nucleon-mark.svg,
nucleon-mark-small.svg and nucleon-lockup.svg; the app icon tiles
nucleon-icon.svg and nucleon-icon-small.svg; the project-file icons
nucleon-project.svg and nucleon-project-small.svg; and the two splashes:
splash.svg and splash-loading.svg.
"""
import io
import re
import sys
from pathlib import Path

import cairosvg
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, str(Path(__file__).resolve().parent))
import word as wordmark  # noqa: E402

REPO = Path(__file__).resolve().parents[3]
CONCEPTS = REPO / "Gui" / "Resources" / "Branding" / "concepts"
OUT = REPO / "build" / "branding" / "logo" / "brand"

GREY, ORANGE, BLUE = "#999999", "#f28a00", "#307dc3"
DARK, LIGHT = "#1e1e1e", "#f0f0f0"
THEMES = {
    # In the shipped dark and light themes the wordmark takes the mark's grey;
    # white and black are one-colour variants shown only on the brand board.
    "dark": dict(bg=DARK, word=GREY, fills={}),
    "light": dict(bg=LIGHT, word="#5a5a5a", fills={GREY: "#5a5a5a"}),
    "white": dict(bg=DARK, word="#ffffff", fills={GREY: "#ffffff", ORANGE: "#ffffff", BLUE: "#ffffff"}),
    "black": dict(bg=LIGHT, word="#161616", fills={GREY: "#161616", ORANGE: "#161616", BLUE: "#161616"}),
}
MARKS = {
    "snoldelev-b19-circle": "Horns in a circle",
    "snoldelev-b19-circle-dot": "Horns in a circle, blue dot",
    "snoldelev-b19-tri": "Horns in a triangle",
    "valknut-b19-bar-right": "Valknut, blue bar",
    "valknut-b19-plain": "Valknut",
    "snoldelev-b19-tri-corners-tails": "Horns, corners with tails",
    "snoldelev-b19-kiss-apex": "Nucleon (selected)",
    "snoldelev-b19-kiss-bell": "Horns to the points, bell flare",
}


def font(size, bold=False):
    try:
        return ImageFont.truetype("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf", size)
    except OSError:
        return ImageFont.load_default()


def rgb(h):
    h = h.lstrip("#")
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


def raster(svg, w=None, h=None):
    png = cairosvg.svg2png(bytestring=svg.encode(), output_width=w, output_height=h)
    return Image.open(io.BytesIO(png)).convert("RGBA")


def paths(name, fills=None):
    text = (CONCEPTS / f"{name}.svg").read_text()
    body = "\n".join(re.findall(r"<path[^>]*/>", text))
    for a, b in (fills or {}).items():
        body = body.replace(f'fill="{a}"', f'fill="{b}"')
    return body


def bbox(name):
    """Tight bounds of the mark in its 512 box."""
    x0, y0, x1, y1 = raster((CONCEPTS / f"{name}.svg").read_text(), 2048, 2048).getbbox()
    return x0 / 4, y0 / 4, x1 / 4, y1 / 4


def doc(w, h, body, defs=""):
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w:.2f} {h:.2f}" '
            f'width="{w:.2f}" height="{h:.2f}">\n{defs}{body}\n</svg>\n')


def word(x, baseline, scale, fill):
    d, adv = wordmark.word_path(x, baseline, scale)
    return f'<path fill="{fill}" fill-rule="evenodd" d="{d}"/>', adv


def placed(name, fills, x, y, height):
    """The mark cropped to its bounds, top-left at (x, y), drawn `height` tall."""
    x0, y0, x1, y1 = bbox(name)
    s = height / (y1 - y0)
    g = (f'<g transform="translate({x - x0 * s:.2f} {y - y0 * s:.2f}) scale({s:.4f})">\n'
         f'{paths(name, fills)}\n</g>')
    return g, (x1 - x0) * s


def lockup(name, theme="dark", pad=24.0):
    """Mark, then the wordmark with its x-height band centred on the mark."""
    t = THEMES[theme]
    mh, sc = 300.0, 1.5
    g, mw = placed(name, t["fills"], pad, pad, mh)
    base = pad + mh / 2 + 35 * sc
    w, adv = word(pad + mw + 0.26 * mh, base, sc, t["word"])
    return pad + mw + 0.26 * mh + adv + pad, mh + 2 * pad, g + "\n" + w


def stacked(name, theme="dark", pad=24.0):
    t = THEMES[theme]
    mh, sc = 300.0, 1.02
    _, adv = word(0, 0, sc, t["word"])
    x0, y0, x1, y1 = bbox(name)
    mw = (x1 - x0) * mh / (y1 - y0)
    width = max(mw, adv) + 2 * pad
    g, _ = placed(name, t["fills"], (width - mw) / 2, pad, mh)
    w, _ = word((width - adv) / 2, pad + mh + 54 + 100 * sc, sc, t["word"])
    return width, pad + mh + 54 + 100 * sc + 4 * sc + pad, g + "\n" + w


def centred(name, cx, cy, size, fills=None):
    """The mark with its bounds centred on (cx, cy), its largest side `size` long."""
    x0, y0, x1, y1 = bbox(name)
    s = size / max(x1 - x0, y1 - y0)
    return (f'<g transform="translate({cx - s * (x0 + x1) / 2:.2f} {cy - s * (y0 + y1) / 2:.2f}) '
            f'scale({s:.4f})">\n{paths(name, fills)}\n</g>')


def spanning(name, cx, top, bottom, fills=None):
    """The mark centred on cx, its bounds running from `top` to `bottom`."""
    x0, y0, x1, y1 = bbox(name)
    size = (bottom - top) * max(x1 - x0, y1 - y0) / (y1 - y0)
    return centred(name, cx, (top + bottom) / 2, size, fills)


def tile(name, bg=DARK, fills=None, scale=0.70, radius=112, span=None):
    """Launcher icon: the mark on a rounded dark tile."""
    g = spanning(name, 256, *span, fills) if span else centred(name, 256, 256, scale * 512, fills)
    return doc(512, 512, f'<rect width="512" height="512" rx="{radius}" fill="{bg}"/>\n{g}')


# The small variants carry a larger mark than the 70% of the full tile, which at
# 16 px leaves the horns merged, and put its top and bottom edges on multiples of
# 64 so they land on whole pixels at 16, 24 and 32 px; the page edges do too.
ICON_SMALL = dict(radius=96, span=(64, 448))
PAGE = dict(x0=72, y0=24, x1=440, y1=488, fold=128, r=48, span=(208, 432))
PAGE_SMALL = dict(x0=64, y0=0, x1=448, y1=512, fold=128, r=32, span=(128, 448))


def page(name, x0, y0, x1, y1, fold, r, span):
    """Project-file icon: the mark on a dark page with a grey folded top-right corner."""
    fr = fold / 4
    sheet = (f'<path fill="{DARK}" d="M{x0 + r},{y0} L{x1 - fold},{y0} L{x1},{y0 + fold} '
             f'L{x1},{y1 - r} A{r},{r} 0 0 1 {x1 - r},{y1} L{x0 + r},{y1} '
             f'A{r},{r} 0 0 1 {x0},{y1 - r} L{x0},{y0 + r} A{r},{r} 0 0 1 {x0 + r},{y0} Z"/>')
    flap = (f'<path fill="{GREY}" d="M{x1 - fold},{y0} L{x1 - fold},{y0 + fold - fr} '
            f'A{fr},{fr} 0 0 0 {x1 - fold + fr},{y0 + fold} L{x1},{y0 + fold} Z"/>')
    g = spanning(name, (x0 + x1) / 2, *span)
    return doc(512, 512, f'{sheet}\n{flap}\n{g}')


GROUND_TOP, GROUND_BOTTOM = "#242424", "#1a1a1a"
# (canvas height, lockup top, lockup width); the lockup is centred across.
SPLASHES = {
    "splash": (464, 136.0, 528.0),
    "splash-loading": (300, 50.0, 400.0),
}


def splash(name, kind="splash"):
    """The lockup on a plain dark vertical-gradient ground."""
    H, y, lw = SPLASHES[kind]
    W = 768
    x = (W - lw) / 2
    w, h, body = lockup(name, "dark", pad=0.0)
    s = lw / w
    defs = ('<defs>\n'
            f'<linearGradient id="ground" x1="0" y1="0" x2="0" y2="{H}" '
            'gradientUnits="userSpaceOnUse">'
            f'<stop offset="0" stop-color="{GROUND_TOP}"/>'
            f'<stop offset="1" stop-color="{GROUND_BOTTOM}"/></linearGradient>\n'
            '</defs>\n')
    body = (f'<rect width="{W}" height="{H}" fill="url(#ground)"/>\n'
            f'<g transform="translate({x:.2f} {y:.2f}) scale({s:.4f})">\n{body}\n</g>')
    return doc(W, H, body, defs)


def splashes(name):
    for kind in SPLASHES:
        (MASTERS / f"{kind}.svg").write_text(splash(name, kind))


# Simplified drawings used from 32 px down.
SMALL = {"snoldelev-b19-kiss-apex": "snoldelev-b19-kiss-apex-small"}
MASTERS = CONCEPTS.parent


def themed(name, theme, size=512):
    if size <= 32:
        name = SMALL.get(name, name)
    return doc(512, 512, paths(name, THEMES[theme]["fills"]))


def masters(name):
    """Write the master SVGs from a concept."""
    small = SMALL[name]
    (MASTERS / "nucleon-mark.svg").write_text((CONCEPTS / f"{name}.svg").read_text())
    (MASTERS / "nucleon-mark-small.svg").write_text((CONCEPTS / f"{small}.svg").read_text())
    w, h, body = lockup(name)
    mark, _, text = body.rpartition("\n")
    (MASTERS / "nucleon-lockup.svg").write_text(
        doc(w, h, f'<g id="mark">\n{mark}\n</g>\n<g id="wordmark">\n{text}\n</g>'))
    (MASTERS / "nucleon-icon.svg").write_text(tile(name))
    (MASTERS / "nucleon-icon-small.svg").write_text(tile(small, **ICON_SMALL))
    (MASTERS / "nucleon-project.svg").write_text(page(name, **PAGE))
    (MASTERS / "nucleon-project-small.svg").write_text(page(small, **PAGE_SMALL))


# ------------------------------------------------------------------ boards

def fit(svg, bw, bh):
    probe = raster(svg, 64)
    k = min(bw / probe.width, bh / probe.height)
    return raster(svg, max(1, round(probe.width * k)), max(1, round(probe.height * k)))


def panel(img, box, bg, svg, inset=0.14, label=None):
    x, y, w, h = box
    d = ImageDraw.Draw(img)
    d.rectangle((x, y, x + w - 1, y + h - 1), fill=rgb(bg))
    art = fit(svg, w * (1 - 2 * inset), h * (1 - 2 * inset))
    img.alpha_composite(art, (x + (w - art.width) // 2, y + (h - art.height) // 2))
    if label:
        d.text((x, y + h + 8), label, fill=(150, 150, 150), font=font(15))


CANVAS = "#121212"


def header(img, name, title, kind):
    d = ImageDraw.Draw(img)
    d.text((40, 30), f"{title}  —  {kind}", fill=(225, 225, 225), font=font(26, True))
    d.text((40, 68), name, fill=(140, 140, 140), font=font(16))


def icon_sheet(name, title):
    W, H = 1800, 1080
    img = Image.new("RGBA", (W, H), rgb(CANVAS))
    header(img, name, title, "icon")
    d = ImageDraw.Draw(img)
    panel(img, (40, 110, 560, 560), DARK, themed(name, "dark"), 0.04, "512 px")

    sizes = (256, 128, 64, 48, 32, 24, 16)
    for row, theme in enumerate(("dark", "light")):
        x, y, w, h = 640, 110 + row * 296, 1120, 264
        d.rectangle((x, y, x + w - 1, y + h - 1), fill=rgb(THEMES[theme]["bg"]))
        cx = x + 24
        for s in sizes:
            art = raster(themed(name, theme, s), s, s)
            img.alpha_composite(art, (cx, y + (h - s) // 2))
            cx += s + 56
        ink = (120, 120, 120) if theme == "dark" else (110, 110, 110)
        d.text((x + w - 250, y + h - 28), "256 128 64 48 32 24 16 px", fill=ink, font=font(14))
    d.text((640, 110 + 2 * 296 - 24), "Bare mark on dark and on light", fill=(150, 150, 150),
           font=font(15))

    # Small sizes blown up so the pixels can be judged.
    y = 730
    cx = 40
    for s, z in ((16, 12), (24, 8), (32, 6)):
        art = raster(themed(name, "dark", s), s, s)
        base = Image.new("RGBA", art.size, rgb(DARK))
        base.alpha_composite(art)
        big = base.resize((s * z, s * z), Image.NEAREST)
        img.alpha_composite(big, (cx, y))
        note = " (small mark)" if name in SMALL else ""
        d.text((cx, y + big.height + 8), f"{s} px, ×{z}{note}", fill=(150, 150, 150),
               font=font(13 if note else 15))
        cx += big.height + 40

    # Launcher tiles on two wallpapers.
    for i, (wall, tbg, th) in enumerate((("#4b5a6b", DARK, "dark"), ("#c9c4bb", DARK, "dark"),
                                         ("#3a3a3a", "#ececec", "light"))):
        x = 800 + i * 330
        d.rectangle((x, y, x + 309, y + 199), fill=rgb(wall))
        cx = x + 20
        for s in (128, 64, 48):
            art = raster(tile(name, tbg, THEMES[th]["fills"]), s, s)
            img.alpha_composite(art, (cx, y + (200 - s) // 2))
            cx += s + 18
    d.text((800, y + 208), "Launcher tile, 128 / 64 / 48 px", fill=(150, 150, 150), font=font(15))

    # Window title bar and a taskbar entry.
    ty = 1000
    d.rectangle((800, ty, 1759, ty + 39), fill=(43, 43, 43))
    img.alpha_composite(raster(themed(name, "dark", 24), 24, 24), (812, ty + 8))
    d.text((846, ty + 10), "OpenNucleon — untitled.ntp", fill=(210, 210, 210), font=font(15))
    d.rectangle((40, ty, 759, ty + 39), fill=(232, 232, 232))
    img.alpha_composite(raster(themed(name, "light", 24), 24, 24), (52, ty + 8))
    d.text((86, ty + 10), "OpenNucleon — untitled.ntp", fill=(40, 40, 40), font=font(15))
    return img.convert("RGB")


def brand_board(name, title):
    W, H = 2080, 1500
    img = Image.new("RGBA", (W, H), rgb(CANVAS))
    header(img, name, title, "brand package")
    d = ImageDraw.Draw(img)

    panel(img, (40, 110, 992, 400), DARK, doc(*lockup(name, "dark")), 0.13, "Primary lockup, dark")
    panel(img, (1048, 110, 992, 400), LIGHT, doc(*lockup(name, "light")), 0.13,
          "Primary lockup, light")

    y = 580
    panel(img, (40, y, 480, 464), DARK, doc(*stacked(name, "dark")), 0.14, "Stacked lockup")
    sp = raster(splash(name), 768, 464)
    img.alpha_composite(sp, (536, y))
    d.text((536, y + 472), "Splash, 768 × 464",
           fill=(150, 150, 150), font=font(15))
    panel(img, (1320, y, 720, 224), DARK, doc(*lockup(name, "white")), 0.16)
    panel(img, (1320, y + 240, 720, 224), LIGHT, doc(*lockup(name, "black")), 0.16,
          "One-colour")

    y = 1120
    used = (CONCEPTS / f"{name}.svg").read_text()
    sw = [("Grey", GREY), ("Orange", ORANGE)] + ([("Blue", BLUE)] if BLUE in used else [])
    sw += [("Grey on light", THEMES["light"]["word"]), ("Ground", DARK)]
    x = 40
    for label, col in sw:
        d.rectangle((x, y, x + 149, y + 149), fill=rgb(col), outline=(70, 70, 70))
        d.text((x, y + 158), label, fill=(200, 200, 200), font=font(15))
        d.text((x, y + 180), col, fill=(140, 140, 140), font=font(14))
        x += 170
    d.text((40, y + 214), "Palette", fill=(150, 150, 150), font=font(15))

    wm = doc(*(lambda p, a: (a + 40, 190, p))(*word(20, 170, 1.5, THEMES["dark"]["word"])))
    panel(img, (x + 20, y, 620, 150), DARK, wm, 0.16, "Wordmark")
    px = x + 20 + 620 + 36
    d.rectangle((px, y, W - 41, y + 149), fill=(43, 43, 43))
    cx = px + 20
    for s in (16, 24, 32, 48, 64):
        img.alpha_composite(raster(themed(name, "dark", s), s, s), (cx, y + (150 - s) // 2))
        cx += s + 22
    img.alpha_composite(fit(doc(*lockup(name, "dark")), W - 41 - cx - 20, 60), (cx + 4, y + 45))
    d.text((px, y + 158), "Small sizes and a toolbar-height lockup", fill=(150, 150, 150),
           font=font(15))
    return img.crop((0, 0, W, y + 260)).convert("RGB")


def main(names):
    chosen = {n: t for n, t in MARKS.items() if not names or n in names}
    # Tracked SVGs first, so a failure in the review boards cannot leave them stale.
    for name in chosen:
        (CONCEPTS / f"{name}-lockup.svg").write_text(doc(*lockup(name)))
        (CONCEPTS / f"{name}-lockup-stacked.svg").write_text(doc(*stacked(name)))
        if name in SMALL:
            masters(name)
            splashes(name)
    OUT.mkdir(parents=True, exist_ok=True)
    for name, title in chosen.items():
        icon_sheet(name, title).save(OUT / f"{name}-icon.png")
        brand_board(name, title).save(OUT / f"{name}-brand.png")
        print(name)


if __name__ == "__main__":
    main(sys.argv[1:])
