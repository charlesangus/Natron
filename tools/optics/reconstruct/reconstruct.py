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

DEFAULT_WEIGHTS = {"efl": 10, "squeeze": 10, "fnum": 10, "focus": 10, "bfd": 10, "length": 1, "front": 1, "spot": 1, "edge": 10, "rays": 100, "glass": 1}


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


def rims(lens, tracer, spec, py, px):
    """Per-surface clear semi-diameter for the full aperture on axis and the vignetted bundles out to
    the corners of the gate, at every wavelength, and the share of rays lost."""
    grid = T.pupil_grid(3)
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    fields = ((0, 0), (0, 1), (1, 0), (1, 1), (0, -1), (-1, 0))
    bundles = [T.field_rays(lens, fx * tx, fy * ty, grid * (1 if fx == fy == 0 else spec.pupil), py, px) for fx, fy in fields]
    Ps, Ds, Ws = [], [], []
    for P, (_, D) in zip(T.aim(tracer, bundles), bundles):
        for w in range(len(tracer.wavelengths)):
            Ps.append(P)
            Ds.append(D)
            Ws.append(np.full(len(P), w))
    _, _, valid, heights = tracer.trace(np.concatenate(Ps), np.concatenate(Ds), np.concatenate(Ws))
    if not valid.any():
        return None, 1.0
    return np.maximum(heights.max(axis=1), 0.5), 1 - valid.mean()


def spots(lens, tracer, spec, py, px, image_z):
    """Polychromatic RMS spot radius at 0, 0.7 and 1.0 of the gate along y and along x, with the
    off-axis bundles vignetted as for the rims."""
    grid = T.pupil_grid(4)
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    fields = [(0, 0), (0, 0.7 * ty), (0, ty), (0.7 * tx, 0), (tx, 0)]
    bundles = [T.field_rays(lens, fx, fy, grid * (1 if fx == fy == 0 else spec.pupil), py, px) for fx, fy in fields]
    nw, n = len(tracer.wavelengths), len(grid)
    P = np.concatenate([np.tile(P, (nw, 1)) for P in T.aim(tracer, bundles)])
    D = np.concatenate([np.tile(D, (nw, 1)) for _, D in bundles])
    W = np.tile(np.repeat(np.arange(nw), n), len(fields))
    p, _, valid, _ = tracer.trace(P, D, W, image_z)
    out, lost = [], 0.0
    for k in range(len(fields)):
        q, v = p[k * nw * n:(k + 1) * nw * n, :2], valid[k * nw * n:(k + 1) * nw * n]
        lost += 1 - v.mean()
        if v.sum() < 3:
            out.append(FAIL)
            continue
        q = q[v]
        out.append(float(np.sqrt(((q - q.mean(axis=0)) ** 2).sum(axis=1).mean())))
    return out, lost / len(fields)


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
    n_res = 9 + 5 + 2 * len(lens.surfaces) - 1 + len(cauchy)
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
        spot, lost = spots(lens, tracer, spec, py, px, py["backFocusZ"])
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
        w["length"] * (_hinge(abs(length - spec.length) - 0.1 * spec.length) / (0.01 * spec.length) if spec.length else 0.0),
        w["front"] * (_hinge(abs(front - spec.front) - 0.1 * spec.front) / (0.01 * spec.front) if spec.front else 0.0),
        w["rays"] * 100 * lost,
        w["rays"] * 100 * lost_rim,
    ]
    r += [w["spot"] * s / 0.01 for s in spot]
    r += [w["edge"] * _hinge(-e) / 0.01 for e in edges(lens, rim, spec.frozen)]
    r += [w["glass"] * glass_distance(lens.surfaces[i], spec.vendor) / 0.01 for i in sorted(cauchy)]
    report = {
        "efl": py["efl"], "eflX": px["efl"], "squeeze": squeeze, "fnum": py["fNumber"], "bfd": py["bfd"],
        "focusSplit": px["backFocusZ"] - py["backFocusZ"], "length": length, "frontDiameter": front,
        "spots": spot, "rim": rim, "lostRays": lost,
    }
    return np.nan_to_num(np.array(r), nan=FAIL, posinf=FAIL, neginf=-FAIL), report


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
    if not variables:
        return lens
    lo, hi = zip(*(bounds_for(lens, v, spec) for v in variables))
    x0 = np.clip([get(lens, v) for v in variables], lo, hi)
    work = lens.copy()

    def residuals(x):
        for v, value in zip(variables, x):
            put(work, v, value)
        return evaluate(work, spec, cauchy)[0]

    result = least_squares(residuals, x0, bounds=(lo, hi), method="trf", x_scale=[SCALES[v[0]] for v in variables], max_nfev=spec.max_nfev, xtol=1e-12, ftol=1e-12)
    if spec.verbose:
        print("least_squares: %d evaluations, cost %.4g -> %.4g, %s" % (result.nfev, 0.5 * (residuals(x0) ** 2).sum(), result.cost, result.message), file=sys.stderr)
    out = lens.copy()
    for v, value in zip(variables, result.x):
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


def compose(spec):
    c = spec.data["compose"]
    prime = T.load(c["prime"])
    prime = prime.scaled(spec.efl / T.paraxial(prime, "y")["efl"])
    attachment = T.load(c["attachment"])
    n = len(attachment.surfaces)
    air = [i for i in range(n - 1) if not attachment.surfaces[i].is_glass]
    gap = int(c["afocalGap"]) - 1 if "afocalGap" in c else max(air, key=lambda i: attachment.surfaces[i].t)
    if "attachmentScale" in c:
        scale = float(c["attachmentScale"])
    elif spec.front:
        # The beam at the front grows with the attachment's length, so the scale whose own beam just
        # fills the front diameter is found by bisection rather than from the seed's rims.
        lo, hi = math.log(0.2), math.log(10.0)
        for _ in range(20):
            mid = 0.5 * (lo + hi)
            lens, _ = assemble(attachment, prime, math.exp(mid), gap, spec)
            if front_rim(lens, spec) * 2 > spec.front:
                hi = mid
            else:
                lo = mid
        scale = math.exp(lo)
    else:
        scale = 1.0
    lens, air = assemble(attachment, prime, scale, gap, spec)
    spec.frozen = set(range(n, len(lens.surfaces)))
    variables, glass = spec_variables(lens, spec)
    if not variables:
        variables = [("curvx", i) for i in range(n) if lens.surfaces[i].cx != 0]
        variables += [("curv", i) for i in range(n) if lens.surfaces[i].kind != "BICONICX" and lens.surfaces[i].c != 0]
        variables += [("thick", i) for i in air + [n - 1]]
    return run_phases(lens, spec, variables, glass)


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
            s.sd = T.sig(report["rim"][i] * 1.02)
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
    notes = "; ".join(x for x in (stop_note, summary, m.get("notes", "")) if x)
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
    args = parser.parse_args(argv)
    spec = Spec(json.loads(Path(args.spec).read_text()), args.spec)
    lens, meta, summary = reconstruct(spec)
    out = Path(args.out) if args.out else T.REPO / "tools" / "optics" / "patent-lenses" / spec.data["vendor"] / (spec.data["name"] + ".zmx")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(T.write_zmx(lens, meta))
    if not args.quiet:
        _, report = evaluate(lens.copy(), spec)
        print("%s\n%s" % (out, summary))
        print("RMS spot (mm) at 0, 0.7y, 1.0y, 0.7x, 1.0x: %s" % ", ".join("%.4f" % s for s in report["spots"]))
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
