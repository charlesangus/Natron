#!/usr/bin/env python3
"""Reconstructs a plausible lens prescription from published specs and seed designs.

usage: reconstruct.py <spec.json> [--out <file.zmx>] [--check] [--quiet]

The spec format and the two modes (compose, optimise) are described in README.md next to this file.
The output goes to tools/optics/patent-lenses/<vendor>/<name>.zmx unless --out is given. --check
then traces it with trace_lens and fails when the engine and this tracer disagree by more than
0.5% on a focal length, the squeeze or the f-number, or when the lens misses a plausibility
criterion (spec targets, spot size, field curvature, bokeh; see quality() and README.md).
"""

import argparse
import json
import math
import sys
from pathlib import Path

import numpy as np
from scipy.optimize import least_squares

sys.path.insert(0, str(Path(__file__).resolve().parent))
import calibrate as C  # noqa: E402
import trace as T  # noqa: E402

MIN_CENTRE = 1.0
MIN_EDGE = 0.8
MIN_AIR = 0.1
CHECK_TOLERANCE = 0.005
FAIL = 1e3
# The spot a bundle with too few rays through counts as (mm), and the largest T - S counted (mm).
SPOT_LOST = 0.5
SPOT_RAMP = 0.05
# The written clear semi-diameters are the traced rims times this, so they do not graze the beam.
RIM_MARGIN = 1.02
# Pupil sampling of the merit's spots: an area-uniform square grid like --check's, since a polar
# grid's outer ring sits right on the vignetting edge and flips in and out of the rims as a whole.
SPOT_GRID = 13
ASTIG_LOST = 2.0
ASTIG_FIELDS = (0.5, 0.7, 0.85, 1.0)
# Pupil fraction of the narrow bundles that find the tangential and sagittal foci, as in calibrate.
ASTIG_PUPIL = 0.15
# Typical step sizes of each kind of variable, so the trust region treats them alike.
SCALES = {"curv": 1e-3, "curvx": 1e-3, "thick": 1.0, "nd": 0.01, "vd": 1.0}

# --check's plausibility criteria, overridable per spec under "check". The defaults come from
# rebuilding two anamorphics with published prescriptions from their specs alone (README.md).
DEFAULT_CRITERIA = {
    "efl": 0.005, "squeeze": 0.01, "fnum": 0.01, "focusSplit": 0.02, "length": 0.15, "front": 0.1,
    "spotRatio": 2.5, "spotMax": 0.06, "curvatureSlack": 0.03, "astigmatism": 0.25,
    "edgeLight": 0.5, "catsEyeOnset": 0.2, "rimDelta": None,
    "refAspect": 0.2, "refRim": 0.2, "refOnset": 0.2, "refEdgeLight": 0.15,
}

DEFAULT_WEIGHTS = {"efl": 10, "squeeze": 10, "fnum": 10, "focus": 10, "bfd": 10, "length": 1, "front": 1, "spot": 1, "astig": 1, "edge": 10, "rays": 10, "glass": 1}
# Length and front diameter are free within these bands (fractions of their targets), inside
# --check's 15% and 10%, and cost only outside them.
LENGTH_BAND = 0.1
FRONT_BAND = 0.07
# A solve ending this far (a fraction of the target) past a band has met it, as far as growing the
# band's weight could tell: the residual there is too small to steer by.
BAND_SLACK = 0.01
# When a solve ends with a band or bfdMin missed, its weight is multiplied by this and the solve
# continues from where it stopped, up to CONSTRAINT_STAGES times in all.
CONSTRAINT_GROWTH = 10.0
CONSTRAINT_STAGES = 3


class Spec:
    def __init__(self, data, path=None):
        self.data = data
        self.path = path
        t = data["targets"]
        self.efl = float(t["efl"])
        self.squeeze = float(t.get("squeeze", 1.0))
        self.fnum = float(t["tstop"]) / float(t.get("tfRatio", 1.0)) if "tstop" in t else float(t["fnum"])
        self.bfd_min = float(t.get("bfdMin", 0.0))
        self.flange = float(t.get("flange", 0.0))
        self.length = t.get("length")
        self.front = t.get("frontDiameter")
        self.gate = [float(v) for v in t.get("gate", [24.89, 18.66])]
        self.close_focus = float(t.get("closeFocus", 5000.0))
        # Off-axis bundles fill this fraction of the pupil diameter: the vignetting the rims allow.
        self.pupil = float(t.get("offAxisPupil", 0.7))
        self.weights = dict(DEFAULT_WEIGHTS, **data.get("weights", {}))
        self.wavelengths = tuple(data.get("wavelengths", T.DEFAULT_WAVELENGTHS))
        self.vendor = data.get("glassVendor", "Schott")
        self.bounds = data.get("bounds", {})
        self.max_nfev = int(data.get("maxEvaluations", 200))
        self.verbose = False
        self.frozen = set()


# Merit


def _hinge(v):
    return max(0.0, v)


_aims = {}


def aimed(tracer, bundles, tag):
    """T.aim, starting from the offsets it found for the same bundles of the last lens evaluated:
    the optimiser's lenses differ little from one evaluation to the next, and a cold aim at the
    edge of an anamorphic field has to walk out from a small field."""
    guess = _aims.get(tag)
    P = T.aim(tracer, bundles, guess=guess if guess is not None and len(guess) == len(bundles) else None)
    _aims[tag] = np.array([p[0, :2] - b[0][0, :2] for p, b in zip(P, bundles)])
    return P


def rims(lens, tracer, spec, py, px):
    """Per-surface clear semi-diameter for the full aperture on axis and the vignetted bundles out to
    the corners of the gate, at every wavelength, and the RMS overshoot (mm) of the rays lost."""
    grid = T.pupil_grid(3)
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    fields = ((0, 0), (0, 1), (1, 0), (1, 1), (0, -1), (-1, 0))
    bundles = [T.field_rays(lens, fx * tx, fy * ty, grid * (1 if fx == fy == 0 else spec.pupil), py, px, start_z=start_z(lens)) for fx, fy in fields]
    Ps, Ds, Ws = [], [], []
    for P, (_, D) in zip(aimed(tracer, bundles, "rims"), bundles):
        for w in range(len(tracer.wavelengths)):
            Ps.append(P)
            Ds.append(D)
            Ws.append(np.full(len(P), w))
    _, _, valid, heights, over = tracer.trace(np.concatenate(Ps), np.concatenate(Ds), np.concatenate(Ws), overshoot=True)
    if not valid.any():
        return None, float(np.sqrt((over ** 2).mean()))
    return np.maximum(heights.max(axis=1), 0.5), float(np.sqrt((over ** 2).mean()))


def start_z(lens):
    """A start plane in front of every point of the first surface that the beam can reach, so that a
    rim larger than the seed's does not start rays behind a concave front."""
    s = lens.surfaces[0]
    c = max(abs(T.paraxial_curvature(s, "x")), abs(T.paraxial_curvature(s, "y")))
    return -(1 / c if c else 0.0) - max(s.sd, 1.0) - 1.0


def spots(lens, tracer, spec, py, px, image_z, rim):
    """Polychromatic RMS spot radius at 0, 0.7 and 1.0 of the gate along y and along x, over the
    full pupil less what the rims cut, and per bundle the RMS overshoot (mm) of the rays lost. A
    bundle with under three rays through gets SPOT_LOST, so that the overshoot, which shrinks
    smoothly as the bundle comes back, is what the optimiser follows.

    The rims are sized for bundles filling only spec.pupil, but a full-pupil ray that happens to
    clear every rim still lands in the image, and --check counts it; a merit over the narrower
    bundle let the optimiser leave those rays badly aberrated. Each ray's weight ramps from 0 to 1
    over its first SPOT_RAMP of clearance inside the tightest rim, so a ray crossing a rim moves
    the spot smoothly instead of in a step."""
    grid = np.vstack([[0.0, 0.0], C.square_grid(SPOT_GRID)])
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    fields = [(0, 0), (0, 0.7 * ty), (0, ty), (0.7 * tx, 0), (tx, 0)]
    bundles = [T.field_rays(lens, fx, fy, grid, py, px, start_z=start_z(lens)) for fx, fy in fields]
    nw, n = len(tracer.wavelengths), len(grid)
    P = np.concatenate([np.tile(P, (nw, 1)) for P in aimed(tracer, bundles, "spots")])
    D = np.concatenate([np.tile(D, (nw, 1)) for _, D in bundles])
    W = np.tile(np.repeat(np.arange(nw), n), len(fields))
    p, _, valid, heights, over = tracer.trace(P, D, W, image_z, overshoot=True)
    if rim is None:
        weight = valid.astype(float)
    else:
        sd = np.asarray(rim) * RIM_MARGIN
        sd[lens.stop] = lens.surfaces[lens.stop].sd
        clearance = (sd[:, None] * (1 + 1e-9) - heights).min(axis=0)
        weight = np.where(valid, np.clip(clearance / SPOT_RAMP, 0.0, 1.0), 0.0)
    # Off axis, a ray outside the pupil fraction the rims are sized for may miss a surface without
    # harm, as the rims would cut it anyway; only the inner rays' overshoot is a lost-ray cost.
    inner = np.tile(np.hypot(grid[:, 0], grid[:, 1]) <= spec.pupil + 1e-9, nw)
    out, lost = [], []
    for k in range(len(fields)):
        sl = slice(k * nw * n, (k + 1) * nw * n)
        q, v = p[sl, :2], weight[sl]
        lost.append(float(np.sqrt((over[sl][inner if k else slice(None)] ** 2).mean())))
        if (v > 0).sum() < 3:
            out.append(SPOT_LOST)
            continue
        q, v = q[v > 0], v[v > 0]
        mean = (q * v[:, None]).sum(axis=0) / v.sum()
        out.append(float(np.sqrt((((q - mean) ** 2).sum(axis=1) * v).sum() / v.sum())))
    return out, lost


def astigmatism(lens, tracer, spec, py, px):
    """Tangential minus sagittal focus (mm) of a narrow bundle at ASTIG_FIELDS of the gate along y,
    then along x, measured as calibrate.Probe.foci does. A bundle that does not get through gives
    ASTIG_LOST."""
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    p0 = ASTIG_PUPIL
    bundles, axes = [], []
    for m in "yx":
        t_axis = 1 if m == "y" else 0
        grid = np.zeros((5, 2))
        grid[1, t_axis], grid[2, t_axis] = p0, -p0
        grid[3, 1 - t_axis], grid[4, 1 - t_axis] = p0, -p0
        for f in ASTIG_FIELDS:
            bundles.append(T.field_rays(lens, f * tx if m == "x" else 0.0, f * ty if m == "y" else 0.0, grid, py, px, start_z=start_z(lens)))
            axes.append(t_axis)
    P = np.concatenate(aimed(tracer, bundles, "astigmatism"))
    D = np.concatenate([D for _, D in bundles])
    p, d, valid, _ = tracer.trace(P, D, np.full(len(P), len(tracer.wavelengths) // 2), py["backFocusZ"])
    out = []
    for k, t_axis in enumerate(axes):
        q, e, v = p[5 * k + 1:5 * k + 5], d[5 * k + 1:5 * k + 5], valid[5 * k + 1:5 * k + 5]
        if not v.all():
            out.append(ASTIG_LOST)
            continue
        z = []
        for a, b, axis in ((0, 1, t_axis), (2, 3, 1 - t_axis)):
            slope = e[a, axis] / e[a, 2] - e[b, axis] / e[b, 2]
            z.append(-(q[a, axis] - q[b, axis]) / slope if abs(slope) > 1e-15 else ASTIG_LOST)
        out.append(float(np.clip(z[0] - z[1], -ASTIG_LOST, ASTIG_LOST)))
    return out


def edges(lens, rim, frozen=()):
    """Edge thickness slack per gap (negative is a violation) and rim steepness slack. A frozen
    surface's own shape is out of the optimiser's reach, so a gap between two of them always passes."""
    out = []
    for i in range(len(lens.surfaces) - 1):
        if i in frozen and i + 1 in frozen:
            out.append(0.0)
            continue
        a, b = lens.surfaces[i], lens.surfaces[i + 1]
        h = max(rim[i], rim[i + 1])
        e = min(a.t + T.surface_sag(b, h, 0.0) - T.surface_sag(a, h, 0.0), a.t + T.surface_sag(b, 0.0, h) - T.surface_sag(a, 0.0, h))
        out.append(e - (MIN_EDGE if a.is_glass else MIN_AIR))
    for i, s in enumerate(lens.surfaces):
        if i in frozen:
            out.append(0.0)
            continue
        c = max(abs(s.c), abs(s.cx), abs(1 / s.rot) if s.rot else 0.0)
        out.append(0.95 - c * rim[i])
    return out


def glass_distance(surface, vendor):
    """A smooth minimum over the vendor's glasses of the catalogue's nearest-glass score, so that
    continuous (nd, Vd) stay near real glass and the snap afterwards is a small step."""
    table = _vendor_table(vendor)
    d2 = (1 - table[:, 0] / surface.nd) ** 2 + (1 - table[:, 1] / surface.vd) ** 2
    tau = 1e-5
    low = d2.min()
    return math.sqrt(max(0.0, low - tau * math.log(np.exp(-(d2 - low) / tau).sum())))


_tables = {}


def _vendor_table(vendor):
    if vendor not in _tables:
        _tables[vendor] = np.array([(g["nd"], g["vd"]) for g in T.catalogue().glasses if g["vendor"] == vendor])
    return _tables[vendor]


def solve_stop(lens, fnum):
    """Sizes the stop so the y-meridian paraxial f-number is fnum."""
    py = T.paraxial(lens, "y")
    lens.surfaces[lens.stop].sd = abs(py["efl"]) / (2 * fnum) * py["stopMagnification"]


def evaluate(lens, spec, cauchy=()):
    """Residuals and a report of the lens against the spec's targets."""
    w = spec.weights
    n_res = 8 + 5 + 5 + 2 * len(ASTIG_FIELDS) + 2 * len(lens.surfaces) - 1 + len(cauchy)
    with np.errstate(all="ignore"):
        py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        if py is None or px is None or py["efl"] <= 0 or px["efl"] <= 0 or lens.stop < 0:
            return np.full(n_res, FAIL), None
        solve_stop(lens, spec.fnum)
        py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        tracer = T.Tracer(lens, spec.wavelengths, spec.vendor, cauchy)
        rim, lost_rim = rims(lens, tracer, spec, py, px)
        if rim is None:
            return np.full(n_res, FAIL), None
        spot, lost = spots(lens, tracer, spec, py, px, py["backFocusZ"], rim)
        astig = astigmatism(lens, tracer, spec, py, px)
    f = spec.efl
    squeeze = py["efl"] / px["efl"]
    length = lens.total_track() + py["bfd"] - spec.flange
    front = 2 * rim[0]
    r = [
        w["efl"] * (py["efl"] - f) / (1e-3 * f),
        w["squeeze"] * (squeeze - spec.squeeze) / (1e-3 * spec.squeeze),
        w["fnum"] * (py["fNumber"] - spec.fnum) / (1e-3 * spec.fnum),
        w["focus"] * (px["backFocusZ"] - py["backFocusZ"]) / (1e-4 * f),
        w["bfd"] * _hinge(spec.bfd_min - py["bfd"]) / 0.01,
        w["length"] * (_hinge(abs(length - spec.length) - LENGTH_BAND * spec.length) / (0.01 * spec.length) if spec.length else 0.0),
        w["front"] * (_hinge(abs(front - spec.front) - FRONT_BAND * spec.front) / (0.01 * spec.front) if spec.front else 0.0),
        w["rays"] * lost_rim / 0.01,
    ]
    r += [w["rays"] * x / 0.01 for x in lost]
    r += [w["spot"] * x / 0.01 for x in spot]
    r += [w["astig"] * x / 0.02 for x in astig]
    r += [w["edge"] * _hinge(-e) / 0.01 for e in edges(lens, rim, spec.frozen)]
    r += [w["glass"] * glass_distance(lens.surfaces[i], spec.vendor) / 0.01 for i in sorted(cauchy)]
    report = {
        "efl": py["efl"], "eflX": px["efl"], "squeeze": squeeze, "fnum": py["fNumber"], "bfd": py["bfd"],
        "focusSplit": px["backFocusZ"] - py["backFocusZ"], "length": length, "frontDiameter": front,
        "spots": spot, "astigmatism": astig, "rim": rim, "lostRays": max(lost + [lost_rim]),
    }
    return np.nan_to_num(np.array(r), nan=FAIL, posinf=FAIL, neginf=-FAIL), report


def violations(report, spec):
    """The hard constraints a solution misses, by weight name: BFD under bfdMin, and length and front
    diameter outside their bands."""
    out = []
    if report is None:
        return out
    if report["bfd"] < spec.bfd_min - 0.05:
        out.append("bfd")
    if spec.length and abs(report["length"] / spec.length - 1) > LENGTH_BAND + BAND_SLACK:
        out.append("length")
    if spec.front and abs(report["frontDiameter"] / spec.front - 1) > FRONT_BAND + BAND_SLACK:
        out.append("front")
    return out


# Variables: (kind, surface index) with kind curv, curvx, thick, nd or vd.


def get(lens, v):
    kind, i = v
    s = lens.surfaces[i]
    return {"curv": s.c, "curvx": s.cx, "thick": s.t, "nd": s.nd, "vd": s.vd}[kind]


def put(lens, v, value):
    kind, i = v
    setattr(lens.surfaces[i], {"curv": "c", "curvx": "cx", "thick": "t", "nd": "nd", "vd": "vd"}[kind], float(value))


def bounds_for(lens, v, spec):
    kind, i = v
    b = spec.bounds
    if kind in ("curv", "curvx"):
        c = 1 / float(b.get("minRadius", 0.25 * spec.efl))
        return -c, c
    if kind == "thick":
        low = MIN_CENTRE if lens.surfaces[i].is_glass else MIN_AIR
        return low, max(float(b.get("maxThickness", spec.efl)), lens.surfaces[i].t * 1.5)
    if kind == "nd":
        return tuple(b.get("nd", (1.45, 2.0)))
    return tuple(b.get("vd", (18.0, 95.0)))


def optimise(lens, spec, variables, cauchy=()):
    """Least squares on the variables. Length, front diameter and bfdMin act as hard constraints:
    free inside their bands, and when a solve ends outside one, its weight grows and the solve goes
    on from there. A heavy weight from the start would pull the design into the band before the
    image terms have shaped it."""
    if not variables or spec.max_nfev <= 0:
        return lens
    lo, hi = zip(*(bounds_for(lens, v, spec) for v in variables))
    x = np.clip([get(lens, v) for v in variables], lo, hi)
    work = lens.copy()

    def residuals(x):
        for v, value in zip(variables, x):
            put(work, v, value)
        return evaluate(work, spec, cauchy)[0]

    weights = dict(spec.weights)
    budget = spec.max_nfev
    try:
        for stage in range(CONSTRAINT_STAGES + 1):
            start = 0.5 * (residuals(x) ** 2).sum()
            result = least_squares(residuals, x, bounds=(lo, hi), method="trf", x_scale=[SCALES[v[0]] for v in variables], max_nfev=budget, xtol=1e-12, ftol=1e-12)
            x = result.x
            residuals(x)
            missed = violations(evaluate(work.copy(), spec, cauchy)[1], spec)
            if spec.verbose:
                print("least_squares: %d evaluations, cost %.4g -> %.4g, %s%s" % (result.nfev, start, result.cost, result.message, "; outside: " + ", ".join(missed) if missed else ""), file=sys.stderr)
            # A constraint stage that ends inside every band but out of evaluations has spent them
            # pulling the design in; the grown weights cost nothing inside the bands, so the solve
            # goes on with them to win back the image quality the pull cost.
            if stage == CONSTRAINT_STAGES or not missed and (stage == 0 or result.status != 0):
                break
            for k in missed:
                spec.weights[k] *= CONSTRAINT_GROWTH
            budget = max(spec.max_nfev // 2, 20)
    finally:
        spec.weights = weights
    out = lens.copy()
    for v, value in zip(variables, x):
        put(out, v, value)
    return out


def snap_glass(lens, spec, surfaces):
    """Replaces each optimised (nd, Vd) by the nearest catalogue glass of the spec's vendor."""
    for i in surfaces:
        s = lens.surfaces[i]
        g, _ = T.catalogue().nearest(spec.vendor, s.nd, s.vd)
        s.nd, s.vd, s.glass = g["nd"], g["vd"], g["name"]


def spec_variables(lens, spec, offset=0):
    """The spec's variables; surface numbers are the .zmx's (1-based) in the working system."""
    out = []
    for kind in ("curv", "curvx", "thick"):
        out += [(kind, n - 1 + offset) for n in spec.data.get("variables", {}).get(kind, [])]
    glass = [n - 1 + offset for n in spec.data.get("variables", {}).get("glass", [])]
    n = len(lens.surfaces)
    for kind, i in out + [("glass", i) for i in glass]:
        if not 0 <= i < n:
            raise SystemExit("reconstruct.py: %s variable on surface %d, which the working system does not have" % (kind, i + 1))
        if kind == "glass" and not lens.surfaces[i].is_glass:
            raise SystemExit("reconstruct.py: glass variable on surface %d, which is followed by air" % (i + 1))
        if kind == "thick" and i == n - 1:
            raise SystemExit("reconstruct.py: thick variable on the last surface; the back focus is solved, not optimised")
    return out, glass


def run_phases(lens, spec, variables, glass):
    if glass:
        lens = optimise(lens, spec, variables + [(k, i) for i in glass for k in ("nd", "vd")], cauchy=set(glass))
        snap_glass(lens, spec, glass)
    return optimise(lens, spec, variables)


# Modes


def resolve_afocal(attachment, gap):
    """Sets attachment spacing gap so the attachment has no power in x; power is linear in one spacing."""
    a = attachment.copy()
    t0 = a.surfaces[gap].t
    p0 = T.afocal_power(a, "x")
    a.surfaces[gap].t = t0 + 1.0
    p1 = T.afocal_power(a, "x")
    attachment.surfaces[gap].t = t0 - p0 / (p1 - p0) if p1 != p0 else t0


def assemble(attachment, prime, scale, gap, spec):
    a = attachment.scaled(scale)
    air = [i for i in range(len(a.surfaces) - 1) if not a.surfaces[i].is_glass]
    resolve_afocal(a, gap)
    a.surfaces[-1].t = float(spec.data["compose"].get("gap", 2.0))
    return T.Lens(a.surfaces + prime.copy().surfaces, fnum=spec.fnum, image_distance=prime.image_distance), air


def front_rim(lens, spec):
    with np.errstate(all="ignore"):
        solve_stop(lens, spec.fnum)
        tracer = T.Tracer(lens, spec.wavelengths, spec.vendor)
        rim, _ = rims(lens, tracer, spec, T.paraxial(lens, "y"), T.paraxial(lens, "x"))
    return rim[0] if rim is not None else math.inf


COVERAGE_STEPS = 20


def coverage(lens, spec):
    """The largest fractions of the gate's half width and half height, in steps of 1/COVERAGE_STEPS,
    out to which every ray of the vignetted bundles gets through, as (x, y)."""
    with np.errstate(all="ignore"):
        solve_stop(lens, spec.fnum)
        py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        if py is None or px is None:
            return 0.0, 0.0
        tracer = T.Tracer(lens, spec.wavelengths, spec.vendor)
        grid = T.pupil_grid(3) * spec.pupil
        fractions = np.arange(1, COVERAGE_STEPS + 1) / COVERAGE_STEPS
        ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
        bundles = [T.field_rays(lens, f * tx, 0.0, grid, py, px, start_z=start_z(lens)) for f in fractions]
        bundles += [T.field_rays(lens, 0.0, f * ty, grid, py, px, start_z=start_z(lens)) for f in fractions]
        P = np.concatenate(T.aim(tracer, bundles))
        D = np.concatenate([D for _, D in bundles])
        valid = tracer.trace(P, D, np.full(len(P), len(tracer.wavelengths) // 2))[2]
    reach = []
    for ok in valid.reshape(2, COVERAGE_STEPS, len(grid)).all(axis=2):
        lost = np.flatnonzero(~ok)
        reach.append(float(fractions[lost[0]] - 1 / COVERAGE_STEPS) if len(lost) else 1.0)
    return tuple(reach)


def choose_scale(attachment, prime, gap, spec):
    """The attachment scale whose beam fills the front diameter, among the scales at which the whole
    gate gets through. The beam grows with the scale, but so do the attachment's surfaces, so how
    much of the field passes changes little with scale and is checked over a range first."""
    scales = np.exp(np.linspace(math.log(0.5), math.log(8.0), 17))
    reach = [coverage(assemble(attachment, prime, k, gap, spec)[0], spec) for k in scales]
    covered = [k for k, r in zip(scales, reach) if min(r) >= 1.0]
    if not covered:
        best = max(range(len(scales)), key=lambda i: min(reach[i]))
        print("reconstruct.py: the attachment passes only %.2g of the gate's half width and %.2g of its half height at any scale; "
              "the optimiser has to open it up" % reach[best], file=sys.stderr)
        covered = [scales[best]]
    lo, hi = math.log(min(covered)), math.log(max(covered))
    if not spec.front:
        return math.exp(min(max(0.0, lo), hi))

    def fits(k):
        return front_rim(assemble(attachment, prime, math.exp(k), gap, spec)[0], spec) * 2 <= spec.front

    if not fits(lo):
        print("reconstruct.py: covering the gate takes a front clear diameter over %g" % spec.front, file=sys.stderr)
        return math.exp(lo)
    if fits(hi):
        return math.exp(hi)
    for _ in range(20):
        mid = 0.5 * (lo + hi)
        if fits(mid):
            lo = mid
        else:
            hi = mid
    return math.exp(lo)


def compose(spec):
    c = spec.data["compose"]
    prime = T.load(c["prime"])
    prime = prime.scaled(spec.efl / T.paraxial(prime, "y")["efl"])
    attachment = T.load(c["attachment"])
    n = len(attachment.surfaces)
    air = [i for i in range(n - 1) if not attachment.surfaces[i].is_glass]
    glass = [i for i in range(n - 1) if attachment.surfaces[i].is_glass]
    gap = int(c["afocalGap"]) - 1 if "afocalGap" in c else max(air, key=lambda i: attachment.surfaces[i].t)
    scale = float(c["attachmentScale"]) if "attachmentScale" in c else choose_scale(attachment, prime, gap, spec)
    lens, air = assemble(attachment, prime, scale, gap, spec)
    m = len(lens.surfaces)
    free = [n + k - 1 for k in c.get("free", [])]
    for i in free:
        if not n <= i < m:
            raise SystemExit("reconstruct.py: compose free surface %d is not a surface of the prime" % (i - n + 1))
    spec.frozen = set(range(n, m)) - set(free)
    variables, glass_vars = spec_variables(lens, spec)
    if not variables:
        variables = [("curvx", i) for i in range(n) if lens.surfaces[i].cx != 0]
        variables += [("curv", i) for i in range(n) if lens.surfaces[i].kind != "BICONICX" and lens.surfaces[i].c != 0]
        variables += [("thick", i) for i in air + [n - 1] + glass]
        variables += [("curv", i) for i in free if lens.surfaces[i].c != 0 and lens.surfaces[i].kind != "STOP"]
        variables += [("thick", i) for i in free if i < m - 1]
    return run_phases(lens, spec, variables, glass_vars)


def optimise_mode(spec):
    seed = T.load(spec.data["seed"])
    lens = seed.scaled(spec.efl / T.paraxial(seed, "y")["efl"])
    lens.fnum = spec.fnum
    topology = spec.data.get("topology", {})
    meridian = topology.get("meridian", "x")
    for number in topology.get("cylinders", []):
        s = lens.surfaces[number - 1]
        c = s.c
        s.kind, s.coef, s.k, s.kx = "BICONICX", [], 0.0, 0.0
        s.c, s.cx = (0.0, c) if meridian == "x" else (c, 0.0)
    variables, glass = spec_variables(lens, spec)
    return run_phases(lens, spec, variables, glass)


# Output


def finish(lens, spec):
    """Rounds to five significant figures, sizes the stop and the rims, and focuses at infinity in y."""
    lens = lens.copy()
    evaluate(lens, spec)
    for s in lens.surfaces:
        s.c = 1 / T.sig(1 / s.c) if s.c else 0.0
        s.cx = 1 / T.sig(1 / s.cx) if s.cx else 0.0
        s.t = T.sig(s.t)
        s.k, s.kx = T.sig(s.k), T.sig(s.kx)
        s.coef = [T.sig(a) for a in s.coef]
        s.nd, s.vd = T.sig(s.nd, 6), T.sig(s.vd, 4)
    _, report = evaluate(lens, spec)
    for i, s in enumerate(lens.surfaces):
        if i != lens.stop:
            s.sd = T.sig(report["rim"][i] * RIM_MARGIN)
    stop = lens.surfaces[lens.stop]
    stop.sd = T.sig(stop.sd)
    lens.image_distance = T.sig(T.paraxial(lens, "y")["bfd"])
    lens.fnum = T.sig(spec.fnum, 4)
    return lens


def describe(lens, spec):
    f = T.facts(lens, spec.close_focus)
    y, x = f["y"], f["x"]
    split = x.get("focusZ", math.nan) - y.get("focusZ", math.nan)
    return f, (
        "Traced: fY %.4g mm, fX %.4g mm, squeeze %.4g, F# %.3g in y, BFD %.4g mm. X/Y focus split %.3g mm at infinity and %.3g mm at %.4g m; "
        "focus is by image-plane shift only." % (y["efl"], x["efl"], f["squeeze"], y["fNumber"], y["bfd"], x["backFocusZ"] - y["backFocusZ"], split, spec.close_focus / 1000)
    )


def output_meta(lens, spec, summary):
    m = spec.data["meta"]
    stop_note = "stop: from T-stop, T%g at a T/F ratio of %g" % (spec.data["targets"]["tstop"], spec.data["targets"].get("tfRatio", 1.0)) if "tstop" in spec.data["targets"] else "stop: from F#"
    seed_note = "seed character: " + spec.data["seedCharacter"] if spec.data.get("seedCharacter") else ""
    notes = "; ".join(x for x in (stop_note, summary, seed_note, m.get("notes", "")) if x)
    meta = [
        ("product", m["product"]),
        ("confidence", "reconstructed"),
        ("basis", m["basis"]),
        ("method", {"compose": "composed", "optimise": "optimised"}[spec.data["mode"]]),
        ("source", ", ".join(spec.data.get("sources", []))),
    ]
    if "blades" in m:
        meta.append(("blades", str(m["blades"])))
    meta.append(("character", m["character"]))
    meta.append(("efl", "%g" % spec.efl))
    meta.append(("fnum", "%g" % T.sig(spec.fnum, 3)))
    if spec.squeeze != 1.0:
        meta.append(("squeeze", "%g" % spec.squeeze))
    meta.append(("notes", notes))
    return meta


def check(path, lens, spec):
    py_facts = T.facts(lens, spec.close_focus)
    engine = T.run_trace_lens(path, focus=spec.close_focus, vendor=spec.vendor)
    problems = []
    for name, a, b in (
        ("fY", py_facts["y"]["efl"], engine["y"]["efl"]),
        ("fX", py_facts["x"]["efl"], engine["x"]["efl"]),
        ("squeeze", py_facts["squeeze"], engine["squeeze"]),
        ("F#", py_facts["y"]["fNumber"], engine["y"]["fNumber"]),
    ):
        if b is None or abs(a - b) > CHECK_TOLERANCE * abs(b):
            problems.append("%s: python %r, trace_lens %r" % (name, a, b))
    return problems


def check_seed(spec):
    """The lens a reconstruction's spots and bokeh rim are held to: "check": {"seed": ...}, else the
    optimise seed or the composed prime, scaled to the target focal length and stopped to its F#."""
    path = spec.data.get("check", {}).get("seed") or spec.data.get("seed") or spec.data["compose"]["prime"]
    seed = T.load(path)
    seed = seed.scaled(spec.efl / T.paraxial(seed, "y")["efl"])
    solve_stop(seed, spec.fnum)
    return seed


def quality(lens, spec, measured=None, seed=None, reference=None):
    """Plausibility failures of a reconstruction against its spec, its seed and, when the spec's
    "check" names one, a reference lens with the real prescription (calibration only)."""
    c = dict(DEFAULT_CRITERIA, **{k: v for k, v in spec.data.get("check", {}).items() if k in DEFAULT_CRITERIA})
    m = measured or C.measure(lens, spec.gate, spec.close_focus, spec.vendor)
    s = seed or C.measure(check_seed(spec), spec.gate, spec.close_focus, spec.vendor)
    problems = []

    def need(ok, text):
        if not ok:
            problems.append(text)

    need(abs(m["efl"]["y"] / spec.efl - 1) <= c["efl"], "fY %.4g is not within %g%% of %g" % (m["efl"]["y"], 100 * c["efl"], spec.efl))
    need(abs(m["squeeze"] / spec.squeeze - 1) <= c["squeeze"], "squeeze %.4g is not within %g%% of %g" % (m["squeeze"], 100 * c["squeeze"], spec.squeeze))
    need(abs(m["fnum"]["y"] / spec.fnum - 1) <= c["fnum"], "F# %.4g is not within %g%% of %.4g" % (m["fnum"]["y"], 100 * c["fnum"], spec.fnum))
    split = T.paraxial(lens, "x")["backFocusZ"] - T.paraxial(lens, "y")["backFocusZ"]
    need(abs(split) <= c["focusSplit"], "X/Y focus split at infinity %.3g mm exceeds %g" % (split, c["focusSplit"]))
    need(m["bfd"] >= spec.bfd_min - 0.05, "BFD %.4g mm is under bfdMin %g" % (m["bfd"], spec.bfd_min))
    if spec.length:
        length = m["length"] - spec.flange
        need(abs(length / spec.length - 1) <= c["length"], "length %.4g mm is not within %g%% of %g" % (length, 100 * c["length"], spec.length))
    if spec.front:
        need(abs(m["frontDiameter"] / spec.front - 1) <= c["front"], "front clear diameter %.4g mm is not within %g%% of %g" % (m["frontDiameter"], 100 * c["front"], spec.front))
    for k in "yx":
        for f, a, b in zip(C.SPOT_FIELDS, m["spot"][k], s["spot"][k]):
            need(math.isfinite(a), "no %s spot at field %g: the bundle does not get through" % (k, f))
            need(not a > c["spotRatio"] * b, "%s RMS spot %.4f mm at field %g is over %g x the seed's %.4f" % (k, a, f, c["spotRatio"], b))
            need(not a > c["spotMax"], "%s RMS spot %.4f mm at field %g is over %g mm" % (k, a, f, c["spotMax"]))
        t = [x[0] for x in m["curvature"][k]]
        sg = [x[1] for x in m["curvature"][k]]
        need(C.monotonic(t, c["curvatureSlack"]) and C.monotonic(sg, c["curvatureSlack"]), "%s field curvature turns back by more than %g mm" % (k, c["curvatureSlack"]))
        astig = max((abs(a - b) for a, b in zip(t, sg) if math.isfinite(a) and math.isfinite(b)), default=math.inf)
        need(astig <= c["astigmatism"], "%s astigmatism %.3g mm exceeds %g" % (k, astig, c["astigmatism"]))
        edge = m["bokeh"][k][-1]["passed"]
        need(edge >= c["edgeLight"], "%s bokeh at the gate edge passes %.2f of the on-axis light, under %g" % (k, edge, c["edgeLight"]))
        need(m["catsEyeOnset"][k] >= c["catsEyeOnset"], "%s cat's eye starts at field %g, before %g" % (k, m["catsEyeOnset"][k], c["catsEyeOnset"]))
        if c["rimDelta"] is not None:
            rim, seed_rim = m["bokeh"][k][0].get("rim", math.nan), s["bokeh"][k][0].get("rim", math.nan)
            need((rim - 1) * (seed_rim - 1) >= 0 and abs(rim - seed_rim) <= c["rimDelta"], "%s bokeh rim %.3g strays from the seed's %.3g" % (k, rim, seed_rim))
    if reference is None and spec.data.get("check", {}).get("reference"):
        reference = C.measure(T.load(spec.data["check"]["reference"]), spec.gate, spec.close_focus, spec.vendor)
    if reference is not None:
        d = C.compare(m, reference)
        for k in "XY":
            need(abs(d["bokehAspect" + k]) <= c["refAspect"], "%s bokeh aspect is %+.0f%% off the reference" % (k, 100 * d["bokehAspect" + k]))
            need(abs(d["bokehRim" + k]) <= c["refRim"], "%s bokeh rim is %+.3g off the reference" % (k, d["bokehRim" + k]))
            need(abs(d["catsEyeOnset" + k]) <= c["refOnset"], "%s cat's-eye onset is %+.2g field off the reference" % (k, d["catsEyeOnset" + k]))
            need(abs(d["edgeLight" + k]) <= c["refEdgeLight"], "%s edge light is %+.2g off the reference" % (k, d["edgeLight" + k]))
    return problems


def reconstruct(spec):
    _aims.clear()
    mode = spec.data["mode"]
    if mode == "compose":
        lens = compose(spec)
    elif mode == "optimise":
        lens = optimise_mode(spec)
    else:
        raise SystemExit("reconstruct.py: unknown mode %r (compose or optimise)" % mode)
    lens = finish(lens, spec)
    lens.name = "Reconstruction: %s" % spec.data["meta"]["basis"]
    _, summary = describe(lens, spec)
    return lens, output_meta(lens, spec, summary), summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("spec")
    parser.add_argument("--out")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--verbose", action="store_true", help="print each solve's progress")
    args = parser.parse_args(argv)
    spec = Spec(json.loads(Path(args.spec).read_text()), args.spec)
    spec.verbose = args.verbose
    lens, meta, summary = reconstruct(spec)
    out = Path(args.out) if args.out else T.REPO / "tools" / "optics" / "patent-lenses" / spec.data["vendor"] / (spec.data["name"] + ".zmx")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(T.write_zmx(lens, meta))
    if not args.quiet:
        _, report = evaluate(lens.copy(), spec)
        print("%s\n%s" % (out, summary))
        print("RMS spot (mm) at 0, 0.7y, 1.0y, 0.7x, 1.0x: %s" % ", ".join("%.4f" % s for s in report["spots"]))
        print("T - S (mm) at %s of y, then of x: %s" % (", ".join("%g" % f for f in ASTIG_FIELDS), ", ".join("%.3f" % a for a in report["astigmatism"])))
        print("length %.4g mm, front clear diameter %.4g mm" % (report["length"], report["frontDiameter"]))
    if args.check:
        problems = check(out, T.load(out), spec)
        problems += quality(T.load(out), spec)
        if problems:
            print("check failed:\n  " + "\n  ".join(problems), file=sys.stderr)
            return 1
        if not args.quiet:
            print("check: trace_lens agrees within %.1f%%; plausibility criteria met" % (100 * CHECK_TOLERANCE))
    return 0


if __name__ == "__main__":
    sys.exit(main())
