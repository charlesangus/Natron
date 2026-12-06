#!/usr/bin/env python3
"""Measures a lens the way a reconstruction is judged and compares two lenses.

usage: calibrate.py <lens.zmx> [<reference.zmx>] --gate W H [--json <out>]

measure() gives, per meridian, the paraxial facts, the RMS spot at 0, 0.7 and 1.0 of the gate, the
sagittal and tangential focus against field, and the out-of-focus bokeh of a point at infinity with
the lens focused at 5 m: its size, aspect, the light its rims pass (cat's eye) and how bright its
rim is against its centre. Every bundle is clipped by the lens's own rims, as Natron renders it.
compare() reports a lens against a reference in the terms reconstruct.py --check thresholds use.
"""

import argparse
import json
import math
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import trace as T  # noqa: E402

SPOT_FIELDS = (0.0, 0.7, 1.0)
CURVE_FIELDS = (0.0, 0.25, 0.5, 0.7, 0.85, 1.0)
BOKEH_FIELDS = (0.0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1.0)
# A bundle passing less than this share of the on-axis light has started to cat's-eye.
CATS_EYE_ONSET = 0.95
# Rays past this share of the bokeh's elliptical radius count as its rim; a uniform disc puts
# 1 - 0.8^2 of its light there.
RIM_RADIUS = 0.8


def square_grid(n):
    """n x n points on [-1, 1]^2 inside the unit disc: uniform area sampling, so ray counts are areas."""
    a = np.linspace(-1, 1, n)
    g = np.stack(np.meshgrid(a, a), -1).reshape(-1, 2)
    return g[(g ** 2).sum(axis=1) <= 1]


def clipped(tracer, P, D, w, image_z):
    """Traces and keeps only rays inside every rim, the stop included."""
    p, d, valid, heights = tracer.trace(P, D, w, image_z)
    sd = np.array([s.sd if s.sd > 0 else np.inf for s in tracer.lens.surfaces])
    valid &= (heights <= sd[:, None] * (1 + 1e-9)).all(axis=0)
    return p, d, valid


class Probe:
    """One lens's tracer and paraxial facts; field fractions are of the gate's half width (x) or
    half height (y)."""

    def __init__(self, lens, gate, wavelengths=T.DEFAULT_WAVELENGTHS, vendor="Schott"):
        self.lens = lens
        self.gate = gate
        self.py, self.px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        self.tracer = T.Tracer(lens, wavelengths, vendor)
        self.image_z = self.py["backFocusZ"]

    def tangents(self, meridian, field):
        if meridian == "y":
            return 0.0, field * self.gate[1] / 2 / self.py["efl"]
        return field * self.gate[0] / 2 / self.px["efl"], 0.0

    def bundle(self, meridian, field, grid):
        """A bundle filling `grid` (in units of each meridian's entrance pupil semi-diameter) around
        the real chief ray, which is aimed at the stop centre."""
        tx, ty = self.tangents(meridian, field)
        P, D = T.field_rays(self.lens, tx, ty, np.vstack([[0.0, 0.0], grid]), self.py, self.px)
        P = T.aim(self.tracer, [(P, D)])[0]
        return P[1:], D[1:]

    def spot(self, meridian, field):
        """Polychromatic RMS spot radius (mm) at the paraxial y focus, over the full pupil less
        what the rims cut."""
        grid = square_grid(15)
        P, D = self.bundle(meridian, field, grid)
        nw = len(self.tracer.wavelengths)
        w = np.repeat(np.arange(nw), len(P))
        p, _, v = clipped(self.tracer, np.tile(P, (nw, 1)), np.tile(D, (nw, 1)), w, self.image_z)
        if v.sum() < 3:
            return math.nan
        q = p[v, :2]
        return float(np.sqrt(((q - q.mean(axis=0)) ** 2).sum(axis=1).mean()))

    def foci(self, meridian, field, pupil=0.15):
        """Tangential and sagittal focus z of a narrow bundle at the field, relative to the paraxial
        y focus: where pairs of rays either side of the chief ray cross, in the plane of the field
        (tangential) and across it (sagittal)."""
        t_axis = 1 if meridian == "y" else 0
        s_axis = 1 - t_axis
        grid = np.zeros((4, 2))
        grid[0, t_axis], grid[1, t_axis] = pupil, -pupil
        grid[2, s_axis], grid[3, s_axis] = pupil, -pupil
        P, D = self.bundle(meridian, field, grid)
        w = np.full(4, len(self.tracer.wavelengths) // 2)
        p, d, v = clipped(self.tracer, P, D, w, self.image_z)
        if not v.all():
            p, d, v = self.tracer.trace(P, D, w, self.image_z)[:3]
            if not v.all():
                return math.nan, math.nan
        out = []
        for a, b, axis in ((0, 1, t_axis), (2, 3, s_axis)):
            slope = d[a, axis] / d[a, 2] - d[b, axis] / d[b, 2]
            gap = p[a, axis] - p[b, axis]
            out.append(float(-gap / slope) if abs(slope) > 1e-15 else math.inf)
        return out[0], out[1]

    def bokeh(self, meridian, field, focus=5000.0, n=61):
        """The blur of a point at infinity with the y focus set to `focus`: the rays that pass every
        rim, sampled uniformly over a disc wider than the entrance pupil so the rims, not the
        sampling, decide its outline."""
        z = T.focus_to(self.lens, focus, "y")
        grid = square_grid(n) * 1.6
        P, D = self.bundle(meridian, field, grid)
        w = np.full(len(P), len(self.tracer.wavelengths) // 2)
        p, _, v = clipped(self.tracer, P, D, w, z)
        return p[v, 0], p[v, 1], int(v.sum())


def shape(hx, hy, count, axis_count):
    """Size, aspect and rim brightness of a bokeh from its ray hits."""
    if count < 20:
        return {"passed": count / axis_count if axis_count else 0.0}
    x, y = hx - hx.mean(), hy - hy.mean()
    sx, sy = float(x.std()), float(y.std())
    ax, ay = np.percentile(np.abs(x), 99.5), np.percentile(np.abs(y), 99.5)
    r = np.sqrt((x / max(ax, 1e-12)) ** 2 + (y / max(ay, 1e-12)) ** 2)
    rim = float((r > RIM_RADIUS).mean() / (1 - RIM_RADIUS ** 2))
    return {
        "passed": count / axis_count,
        "width": float(2 * ax), "height": float(2 * ay),
        "aspect": sy / sx if sx > 0 else math.inf,
        "size": float(2 * math.sqrt(sx * sy) * 2),
        "rim": rim,
    }


def measure(lens, gate, focus=5000.0, vendor="Schott"):
    probe = Probe(lens, gate, vendor=vendor)
    f = T.facts(lens, focus)
    out = {
        "efl": {"y": probe.py["efl"], "x": probe.px["efl"]},
        "squeeze": f["squeeze"],
        "fnum": {"y": probe.py.get("fNumber"), "x": probe.px.get("fNumber")},
        "bfd": probe.py["bfd"],
        "length": lens.total_track() + probe.py["bfd"],
        "frontDiameter": 2 * lens.surfaces[0].sd,
        "focusSplit5m": (f["x"].get("focusZ", math.nan) - f["y"].get("focusZ", math.nan)),
        "spot": {}, "curvature": {}, "bokeh": {},
    }
    with np.errstate(all="ignore"):
        for m in "yx":
            out["spot"][m] = [probe.spot(m, fl) for fl in SPOT_FIELDS]
            out["curvature"][m] = [probe.foci(m, fl) for fl in CURVE_FIELDS]
            axis = probe.bokeh(m, 0.0)
            shapes = []
            for fl in BOKEH_FIELDS:
                hx, hy, count = axis if fl == 0 else probe.bokeh(m, fl)
                shapes.append(shape(hx, hy, count, axis[2]))
            out["bokeh"][m] = shapes
    for m in "yx":
        out["catsEyeOnset"] = out.get("catsEyeOnset", {})
        passed = [s["passed"] for s in out["bokeh"][m]]
        out["catsEyeOnset"][m] = next((fl for fl, p in zip(BOKEH_FIELDS, passed) if p < CATS_EYE_ONSET), math.inf)
    return out


def turn_back(values, slack):
    """How far (mm) past slack a focus-against-field curve turns back: the largest step against its
    sense, taking whichever sense, rising or falling, makes that smaller. Zero for a monotonic curve
    and for wiggles under slack."""
    steps = np.diff([a for a in values if math.isfinite(a)])
    if not len(steps):
        return 0.0
    return float(min(max(0.0, steps.max() - slack), max(0.0, -steps.min() - slack)))


def monotonic(values, slack):
    """Whether a focus-against-field curve keeps one sign of slope, ignoring wiggles under slack (mm)."""
    return turn_back(values, slack) == 0.0


def curvature_summary(m):
    """Per meridian: the tangential and sagittal focus at the gate edge relative to the axis, and
    whether each curve is monotonic."""
    out = {}
    for k, curve in m["curvature"].items():
        t = [c[0] for c in curve]
        s = [c[1] for c in curve]
        out[k] = {"tEdge": t[-1] - t[0], "sEdge": s[-1] - s[0], "tMonotonic": monotonic(t, 0.01), "sMonotonic": monotonic(s, 0.01)}
    return out


def compare(lens, reference):
    """Ratios and differences of a lens's measures against a reference's, keyed by the --check
    criteria that use them."""
    out = {}
    for m in "yx":
        rs, ss = lens["spot"][m], reference["spot"][m]
        out["spotRatio" + m.upper()] = [a / b if b else math.inf for a, b in zip(rs, ss)]
        a = [s.get("aspect", math.nan) for s in lens["bokeh"][m]]
        b = [s.get("aspect", math.nan) for s in reference["bokeh"][m]]
        out["bokehAspect" + m.upper()] = (a[0] / b[0] - 1) if b[0] else math.nan
        out["bokehSize" + m.upper()] = lens["bokeh"][m][0].get("size", math.nan) / reference["bokeh"][m][0].get("size", math.nan) - 1
        out["bokehRim" + m.upper()] = lens["bokeh"][m][0].get("rim", math.nan) - reference["bokeh"][m][0].get("rim", math.nan)
        out["catsEyeOnset" + m.upper()] = lens["catsEyeOnset"][m] - reference["catsEyeOnset"][m]
        out["edgeLight" + m.upper()] = lens["bokeh"][m][-1]["passed"] - reference["bokeh"][m][-1]["passed"]
    return out


def table(m, name):
    rows = ["%s: fY %.3f fX %.3f squeeze %.4f F#y %.3f BFD %.2f length %.1f front %.1f split@5m %.3f"
            % (name, m["efl"]["y"], m["efl"]["x"], m["squeeze"], m["fnum"]["y"], m["bfd"], m["length"], m["frontDiameter"], m["focusSplit5m"])]
    for k in "yx":
        rows.append("  %s spot %s" % (k, " ".join("%.4f" % s for s in m["spot"][k])))
        rows.append("  %s T/S focus %s" % (k, " ".join("%+.3f/%+.3f" % c for c in m["curvature"][k])))
        rows.append("  %s bokeh passed %s" % (k, " ".join("%.2f" % s["passed"] for s in m["bokeh"][k])))
        b = m["bokeh"][k][0]
        rows.append("  %s bokeh on axis: size %.4f aspect %.3f rim %.3f; cat's-eye onset %.2f" % (k, b.get("size", math.nan), b.get("aspect", math.nan), b.get("rim", math.nan), m["catsEyeOnset"][k]))
    return "\n".join(rows)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("lens")
    parser.add_argument("reference", nargs="?")
    parser.add_argument("--gate", type=float, nargs=2, required=True)
    parser.add_argument("--json")
    args = parser.parse_args(argv)
    result = {"lens": measure(T.load(args.lens), args.gate)}
    print(table(result["lens"], args.lens))
    if args.reference:
        result["reference"] = measure(T.load(args.reference), args.gate)
        print(table(result["reference"], args.reference))
        result["compare"] = compare(result["lens"], result["reference"])
        print(json.dumps(result["compare"], indent=1))
    if args.json:
        Path(args.json).write_text(json.dumps(result, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
