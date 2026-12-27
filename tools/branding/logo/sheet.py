"""Dark review sheets: a mark at 16/32/64/256/512 px under a title.

  sheet.py "<name>=<title>" ...   writes build/branding/logo/sheets/<name>.png
"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "branding"))
import render  # noqa: E402

CONCEPTS = REPO / "Gui" / "Resources" / "Branding" / "concepts"
OUT = REPO / "build" / "branding" / "logo" / "sheets"
BG = "#1e1e1e"


def font(size):
    try:
        return ImageFont.truetype("DejaVuSans.ttf", size)
    except OSError:
        return ImageFont.load_default()


def sheet(name, title):
    svg = CONCEPTS / f"{name}.svg"
    bg = render.parse_colour(BG)
    pad, gap, th = 24, 32, 44
    tiles = [render.render_svg(svg, s, s, bg) for s in (16, 32, 64, 256, 512)]
    w = sum(t.width for t in tiles) + gap * (len(tiles) - 1) + 2 * pad
    img = Image.new("RGBA", (w, th + 512 + 2 * pad), bg)
    ImageDraw.Draw(img).text((pad, 16), f"{name}  -  {title}", fill=(190, 190, 190, 255),
                             font=font(17))
    x = pad
    for t in tiles:
        img.alpha_composite(t, (x, th + pad + (512 - t.height) // 2))
        x += t.width + gap
    OUT.mkdir(parents=True, exist_ok=True)
    render.save_png(img.convert("RGB"), OUT / f"{name}.png")


if __name__ == "__main__":
    for arg in sys.argv[1:]:
        name, _, title = arg.partition("=")
        sheet(name, title)
