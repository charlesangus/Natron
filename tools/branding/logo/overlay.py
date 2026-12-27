"""Construction views: a horn mark with its implied triangle drawn over it.

  overlay.py <name>...   writes build/branding/logo/overlays/<name>.png
"""
import sys
from pathlib import Path

import cairosvg

import gen

OUT = Path(__file__).resolve().parents[3] / "build" / "branding" / "logo" / "overlays"


def overlay(name):
    gen.TABLE[name][0](name)
    points = " ".join(f"{x:.1f},{y:.1f}" for x, y in gen.TRIANGLES[name])
    svg = (gen.OUT / f"{name}.svg").read_text()
    head, _, body = svg.partition(">")
    svg = (f'{head}><rect width="512" height="512" fill="#1e1e1e"/>'
           + body.replace("</svg>", f'<polygon points="{points}" fill="none" stroke="#ffffff" '
                                    f'stroke-width="0.7" stroke-opacity="0.6"/></svg>'))
    OUT.mkdir(parents=True, exist_ok=True)
    cairosvg.svg2png(bytestring=svg.encode(), write_to=str(OUT / f"{name}.png"), output_width=900)


if __name__ == "__main__":
    for arg in sys.argv[1:]:
        overlay(arg)
