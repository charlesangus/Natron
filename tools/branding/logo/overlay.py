"""Construction views: a horn mark with its implied triangle drawn over it.

  overlay.py <name>...   writes build/branding/logo/overlays/<name>.svg and .png
"""
import sys
from pathlib import Path

import cairosvg

import gen

OUT = Path(__file__).resolve().parents[3] / "build" / "branding" / "logo" / "overlays"


def overlay(name):
    if name not in gen.TABLE:
        raise SystemExit(f"{name}: not a mark in gen.TABLE")
    OUT.mkdir(parents=True, exist_ok=True)
    # Regenerating the mark is what records its triangle; send the SVG here
    # rather than over the tracked concept.
    gen.OUT = OUT
    gen.TABLE[name][0](name)
    if name not in gen.TRIANGLES:
        raise SystemExit(f"{name}: no implied triangle (only horn marks have one)")
    points = " ".join(f"{x:.1f},{y:.1f}" for x, y in gen.TRIANGLES[name])
    svg = (OUT / f"{name}.svg").read_text()
    head, _, body = svg.partition(">")
    svg = (f'{head}><rect width="512" height="512" fill="#1e1e1e"/>'
           + body.replace("</svg>", f'<polygon points="{points}" fill="none" stroke="#ffffff" '
                                    f'stroke-width="0.7" stroke-opacity="0.6"/></svg>'))
    cairosvg.svg2png(bytestring=svg.encode(), write_to=str(OUT / f"{name}.png"), output_width=900)


if __name__ == "__main__":
    for arg in sys.argv[1:]:
        overlay(arg)
