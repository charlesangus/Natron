#!/usr/bin/env python3
"""Reconstructs a plausible lens prescription from published specs and seed designs.

usage: reconstruct.py <spec.json> [--out <file.zmx>] [--check] [--quiet] [--verbose]

The spec format and the two modes (compose, optimise) are described in README.md next to this file.
The output goes to tools/optics/patent-lenses/<vendor>/<name>.zmx unless --out is given. With --out
the best lens so far is also written there every couple of minutes and on SIGTERM, marked PARTIAL. --check
then traces it with trace_lens and fails when the engine and this tracer disagree by more than
0.5% on a focal length, the squeeze or the f-number, or when the lens misses a plausibility
criterion (spec targets, coverage, spot size, field curvature, bokeh; see quality() and README.md).
"""

import argparse
import copy
import json
import math
import os
import signal
import sys
import time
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
SCALES = {"curv": 1e-3, "curvx": 1e-3, "thick": 1.0, "nd": 0.01, "vd": 1.0, "conic": 0.1}

# --check's plausibility criteria, overridable per spec under "check". The defaults come from
# rebuilding two anamorphics with published prescriptions from their specs alone (README.md).
DEFAULT_CRITERIA = {
    "efl": 0.005, "squeeze": 0.01, "fnum": 0.01, "focusSplit": 0.02, "length": 0.15, "front": 0.1,
    "spotRatio": 2.5, "spotRatioAbove": 0.045, "spotMax": 0.06, "spotMaxEdge": None, "curvatureSlack": 0.03, "astigmatism": 0.25,
    "edgeLight": 0.5, "catsEyeOnset": 0.2, "rimDelta": None,
    "refAspect": 0.2, "refRim": 0.2, "refOnset": 0.2, "refEdgeLight": 0.15, "distortion": None,
    "coverage": 0.0, "cornerLight": C.MIN_CORNER_LIGHT,
}

# spotMaxEdge of an anamorphic whose spec gives neither it nor spotMax.
ANAMORPHIC_SPOT_MAX_EDGE = 0.075

DEFAULT_WEIGHTS = {"efl": 10, "squeeze": 10, "fnum": 10, "focus": 10, "bfd": 10, "length": 1, "front": 1, "spot": 1, "astig": 1, "edge": 10, "rays": 10, "glass": 1, "sag": 10, "distortion": 1, "curvature": 10, "coverage": 10}
# Length and front diameter are free within these bands (fractions of their targets), inside
# --check's 15% and 10%, and cost only outside them.
LENGTH_BAND = 0.1
FRONT_BAND = 0.07
# A solve ending this far (a fraction of the target) past a band has met it, as far as growing the
# band's weight could tell: the residual there is too small to steer by.
BAND_SLACK = 0.01
# When a solve ends with a band or bfdMin missed, its weight is multiplied by this, up to
# GROWTH_LIMIT in all, and the solve continues from where it stopped, up to CONSTRAINT_STAGES times.
CONSTRAINT_GROWTH = 10.0
CONSTRAINT_STAGES = 3
GROWTH_LIMIT = 100.0
# These grow with the most grown constraint: left behind, they become the cheapest thing to give up.
TARGET_TERMS = ("efl", "squeeze", "fnum", "focus")
# A constraint stage whose worst spot ends over this many times where it began, and over --check's
# limit there, has paid for the constraint with the image.
SPOT_LOSS = 1.5
# Relative change of the cost, and of the variables, at which a solve has stopped getting anywhere.
SOLVE_TOLERANCE = 1e-7
# The gate fractions of spots()'s bundles, in its order: the axis, along y, along x.
MERIT_SPOT_FIELDS = (0.0, 0.7, 1.0, 0.7, 1.0)
# Even-asphere orders a spec may vary; coefficient An multiplies r**n.
ASPHERE_ORDERS = (4, 6, 8, 10, 12, 14, 16)
# Default bounds: the conic, and each asphere term's departure (mm) at the surface's rim.
CONIC_BOUNDS = (-10.0, 10.0)
ASPHERE_DEPARTURE = 1.0
# holdSag samples each meridian at this many radii out to rMax.
HOLD_SAMPLES = 8
# A chief ray that does not get through counts as this much distortion (percent).
DISTORTION_LOST = 50.0
# A stated image circle up to this many times the frame diagonal is the diagonal, rounded.
CIRCLE_ROUNDING = 1.005
# The rims' corner bundle follows the solved corner ray out to this many times the paraxial field
# tangent: past it the ray is an extrapolation that would size the rims for nothing real.
CORNER_REACH = 1.6
# The light the rims are sized to pass at the frame corner, over the share --check asks for there:
# room for the ring of rays that sizes them being a polygon and for the corner ray's own tolerance.
CORNER_LIGHT_MARGIN = 1.125
# Seconds between saves of the best lens so far.
SAVE_INTERVAL = 120.0

# The #META keys tools/optics/patent-lenses accepts, in the order its converter writes them.
META_KEYS = ("product", "patent", "example", "confidence", "basis", "method", "source", "blades", "character", "efl", "fnum", "squeeze", "imageCircle", "frame", "notes")
METHODS = {"compose": "composed", "optimise": "optimised"}

# Every key a spec may have, by section. None marks a leaf; a set lists a section's keys.
SPEC_KEYS = {
    "vendor": None, "name": None, "mode": None, "seed": None, "start": None, "seedCharacter": None, "glassVendor": None,
    "maxEvaluations": None, "sources": None, "wavelengths": None,
    "targets": {"efl", "squeeze", "tstop", "tfRatio", "fnum", "bfdMin", "flange", "length", "frontDiameter", "gate", "closeFocus", "offAxisPupil"},
    "compose": {"attachment", "prime", "gap", "free", "afocalGap", "attachmentScale"},
    "topology": {"cylinders", "meridian"},
    "variables": {"curv", "curvx", "thick", "glass", "conic", "asphere"},
    "weights": set(DEFAULT_WEIGHTS),
    "bounds": {"minRadius", "maxThickness", "nd", "vd", "conic", "asphereDeparture"},
    "check": set(DEFAULT_CRITERIA) | {"seed", "reference", "reason"},
    "calibration": {"reference", "seed"},
    "meta": set(META_KEYS),
    "glass": None,
    "holdSag": None,
    "distortion": {"target", "field", "weight"},
}
HOLD_KEYS = {"surface", "rMax", "tol", "weight"}
GLASS_KEYS = {"nd", "vd", "label"}


def spec_error(path, text):
    return SystemExit("reconstruct.py: %s%s" % ("%s: " % path if path else "", text))


def _positive(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and value > 0


def _surface_number(key, path, where):
    try:
        n = int(key)
    except (TypeError, ValueError):
        raise spec_error(path, "%s: %r is not a surface number" % (where, key)) from None
    if n < 1:
        raise spec_error(path, "%s: surface %d; surfaces count from 1" % (where, n))
    return n


def validate(data, path=None):
    """Raises SystemExit naming the first key the spec format does not have, or a value the new
    keys (meta, glass, holdSag, distortion, conic and asphere variables) cannot use."""
    if not isinstance(data, dict):
        raise spec_error(path, "a spec is a JSON object")
    for key, value in data.items():
        if key not in SPEC_KEYS:
            raise spec_error(path, "unknown spec key %r" % key)
        allowed = SPEC_KEYS[key]
        if allowed is None:
            continue
        if not isinstance(value, dict):
            raise spec_error(path, "%r must be an object" % key)
        for sub in value:
            if sub not in allowed:
                raise spec_error(path, "unknown spec key %r" % ("%s.%s" % (key, sub)))
    for key in ("mode", "targets", "meta"):
        if key not in data:
            raise spec_error(path, "missing spec key %r" % key)
    if data["mode"] not in METHODS:
        raise spec_error(path, "unknown mode %r (compose or optimise)" % data["mode"])
    if "efl" not in data["targets"] or not ("tstop" in data["targets"] or "fnum" in data["targets"]):
        raise spec_error(path, "targets need efl and either tstop or fnum")
    if "start" in data and data["mode"] != "optimise":
        raise spec_error(path, "'start' needs mode optimise")
    validate_meta(data, path)
    validate_spot_limits(data, path)
    variables = data.get("variables", {})
    for kind in ("curv", "curvx", "thick", "glass", "conic"):
        for n in variables.get(kind, []):
            _surface_number(n, path, "variables.%s" % kind)
    asphere = variables.get("asphere", {})
    if not isinstance(asphere, dict):
        raise spec_error(path, "variables.asphere maps a surface number to a list of orders, for example {\"3\": [4, 6]}")
    for key, orders in asphere.items():
        _surface_number(key, path, "variables.asphere")
        if not isinstance(orders, list) or not orders or any(o not in ASPHERE_ORDERS for o in orders):
            raise spec_error(path, "variables.asphere.%s: orders must be a list from %s" % (key, ", ".join(map(str, ASPHERE_ORDERS))))
    glass = data.get("glass", {})
    if not isinstance(glass, dict):
        raise spec_error(path, "'glass' maps a surface number to a catalogue name or {\"nd\": .., \"vd\": ..}")
    for key, g in glass.items():
        _surface_number(key, path, "glass")
        if isinstance(g, str):
            continue
        if not isinstance(g, dict):
            raise spec_error(path, "glass.%s must be a catalogue name or an object" % key)
        for sub in g:
            if sub not in GLASS_KEYS:
                raise spec_error(path, "unknown spec key %r" % ("glass.%s.%s" % (key, sub)))
        if not (_positive(g.get("nd")) and g["nd"] > 1 and _positive(g.get("vd"))):
            raise spec_error(path, "glass.%s needs nd above 1 and a positive vd" % key)
    holds = data.get("holdSag", [])
    for k, h in enumerate(holds if isinstance(holds, list) else [holds]):
        where = "holdSag" if isinstance(holds, dict) else "holdSag[%d]" % k
        if not isinstance(h, dict):
            raise spec_error(path, "%s must be an object" % where)
        for sub in h:
            if sub not in HOLD_KEYS:
                raise spec_error(path, "unknown spec key %r" % ("%s.%s" % (where, sub)))
        for sub in ("surface", "rMax", "tol"):
            if sub not in h:
                raise spec_error(path, "%s needs %r" % (where, sub))
        _surface_number(h["surface"], path, where)
        if not (_positive(h["rMax"]) and _positive(h["tol"])):
            raise spec_error(path, "%s: rMax and tol must be positive (mm)" % where)
    d = data.get("distortion")
    if d is not None:
        if "target" not in d:
            raise spec_error(path, "distortion needs 'target' (percent)")
        target = d["target"]
        if isinstance(target, dict):
            for m in target:
                if m not in ("x", "y"):
                    raise spec_error(path, "unknown spec key %r" % ("distortion.target.%s" % m))
        elif not isinstance(target, (int, float)):
            raise spec_error(path, "distortion.target is a percentage or {\"y\": .., \"x\": ..}")
        if "field" in d and not _positive(d["field"]):
            raise spec_error(path, "distortion.field must be a positive fraction of the gate")


def validate_spot_limits(data, path):
    """A spec may ask for a larger spot than the defaults allow only with the reason why."""
    given = data.get("check", {})
    for key in ("spotMax", "spotMaxEdge"):
        if key in given and not _positive(given[key]):
            raise spec_error(path, "check.%s must be a positive number (mm)" % key)
    default = DEFAULT_CRITERIA["spotMax"]
    reason = given.get("reason")
    if max(given.get("spotMax", 0), given.get("spotMaxEdge", 0)) > default and not (isinstance(reason, str) and reason.strip()):
        raise spec_error(path, "check.reason must say why the spot limit is over %g mm" % default)


def validate_meta(data, path):
    """The checks tools/optics/patent-lenses' converter makes on the keys a reconstruction carries."""
    m = data["meta"]
    for key in ("product", "basis", "character"):
        if not m.get(key):
            raise spec_error(path, "meta needs %r" % key)
    if m.get("confidence", "reconstructed") != "reconstructed":
        raise spec_error(path, "meta.confidence of a reconstruction is 'reconstructed'")
    if "method" in m and m["method"] != METHODS[data["mode"]]:
        raise spec_error(path, "meta.method %r does not match mode %r" % (m["method"], data["mode"]))
    if "blades" in m and not (isinstance(m["blades"], int) and not isinstance(m["blades"], bool) and m["blades"] > 0):
        raise spec_error(path, "meta.blades must be a positive integer")
    for key in ("efl", "fnum", "squeeze", "imageCircle"):
        if key in m and not _positive(m[key]):
            raise spec_error(path, "meta.%s must be a positive number" % key)
    if "frame" in m:
        parts = str(m["frame"]).split("x")
        try:
            ok = len(parts) == 2 and all(float(p) > 0 for p in parts)
        except ValueError:
            ok = False
        if not ok:
            raise spec_error(path, "meta.frame must be <width>x<height> in mm, for example 21.95x18.6")


class Spec:
    def __init__(self, data, path=None):
        validate(data, path)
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
        self.frame = [float(v) for v in str(data["meta"]["frame"]).split("x")] if "frame" in data["meta"] else self.gate
        self.stated_circle = data["meta"].get("imageCircle")
        # Off-axis bundles fill this fraction of the pupil diameter: the vignetting the rims allow.
        self.pupil = float(t.get("offAxisPupil", 0.7))
        self.weights = dict(DEFAULT_WEIGHTS, **data.get("weights", {}))
        self.wavelengths = tuple(data.get("wavelengths", T.DEFAULT_WAVELENGTHS))
        self.vendor = data.get("glassVendor", "Schott")
        self.bounds = data.get("bounds", {})
        self.max_nfev = int(data.get("maxEvaluations", 200))
        self.verbose = False
        # Where optimise() reports each lens it evaluates, when the run saves its progress.
        self.progress = None
        self.frozen = set()
        self.distortion = data.get("distortion")
        holds = data.get("holdSag", [])
        self.hold_specs = holds if isinstance(holds, list) else [holds]
        # Filled in when the working system exists: (surface index, rMax, tol, weight, seed surface).
        self.holds = []
        # Surfaces whose glass the spec gives as explicit nd and Vd, and the notes recording them.
        self.fixed_glass = set()
        self.glass_notes = []

    def meridians(self):
        return "yx" if self.squeeze != 1.0 else "y"

    def image_circle(self):
        """The image circle (mm) the lens ships with: the stated one, or the frame's diagonal when
        the stated one is larger. The merit and --check see the lens over its frame only, so a
        larger circle would promise an image nothing has looked at."""
        diagonal = math.hypot(*self.frame)
        if self.stated_circle and self.stated_circle <= CIRCLE_ROUNDING * diagonal:
            return float(self.stated_circle)
        return math.ceil(10 * diagonal - 1e-9) / 10

    def coverage_targets(self):
        return C.coverage_targets(self.frame, self.image_circle(), self.squeeze == 1.0)

    def distortion_target(self, meridian):
        target = self.distortion["target"]
        if isinstance(target, dict):
            return float(target[meridian]) if meridian in target else None
        return float(target)

    def distortion_terms(self):
        """The meridians the distortion residual covers, with their targets (percent)."""
        if not self.distortion:
            return []
        return [(m, t) for m in self.meridians() for t in [self.distortion_target(m)] if t is not None]

    def distortion_field(self):
        return float((self.distortion or {}).get("field", 1.0))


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


def covered(lens, tracer, spec, py, px):
    """How far (mm) the image falls short of each of the spec's coverage targets with the lens
    focused as the lens table bakes it, and the chief ray to the corner, as C.solve_chief() has it."""
    targets = spec.coverage_targets() * C.COVERAGE_MARGIN
    image_z = T.focus_to(lens, C.BAKE_FOCUS, "y")
    if image_z is None:
        return np.hypot(*targets.T), None
    gap, rays = C.coverage(tracer, targets, image_z, py, px, guess=_aims.get("coverage"))
    # NaN sends a target that was out of reach straight to the solve in steps.
    _aims["coverage"] = np.where(gap[:, None] > 0, np.nan, rays)
    if len(targets) == 1:
        x, y = np.array(spec.frame) / math.hypot(*spec.frame)
        ray = rays[0, [1, 1, 3, 3]] * (x, y, x, y)
    else:
        ray = rays[2]
    paraxial = math.hypot(spec.frame[0] / 2 / px["efl"], spec.frame[1] / 2 / py["efl"])
    return gap, ray * min(1.0, CORNER_REACH * paraxial / max(math.hypot(*ray[2:]), 1e-9))


def corner_pupil(spec):
    """The pupil fraction of the bundle the rims let through at the frame corner. The light a bundle
    carries goes with its area, so this is the root of the share --check asks for, with a margin. A
    bundle as wide as the gate's grows the rims until the elements' edges turn negative."""
    return min(spec.pupil, math.sqrt(CORNER_LIGHT_MARGIN * criteria(spec)["cornerLight"]))


def rims(lens, tracer, spec, py, px, corner=None):
    """Per-surface clear semi-diameter for the full aperture on axis and the vignetted bundles out to
    the corners of the gate, at every wavelength, and the RMS overshoot (mm) of the rays lost.
    corner adds a narrow bundle around the chief ray that lands in the frame's corner: under barrel
    distortion the gate's paraxial tangents land short of it, and rims sized for those alone can
    leave the corner dark."""
    grid = T.pupil_grid(3)
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    fields = ((0, 0), (0, 1), (1, 0), (1, 1), (0, -1), (-1, 0))
    bundles = [T.field_rays(lens, fx * tx, fy * ty, grid * (1 if fx == fy == 0 else spec.pupil), py, px, start_z=T.start_z(lens)) for fx, fy in fields]
    beams = [(P, D) for P, (_, D) in zip(aimed(tracer, bundles, "rims"), bundles)]
    if corner is not None:
        beams.append(C.chief_bundle(corner, grid * corner_pupil(spec), lens, py, px))
    Ps, Ds, Ws = [], [], []
    for P, D in beams:
        for w in range(len(tracer.wavelengths)):
            Ps.append(P)
            Ds.append(D)
            Ws.append(np.full(len(P), w))
    _, _, valid, heights, over = tracer.trace(np.concatenate(Ps), np.concatenate(Ds), np.concatenate(Ws), overshoot=True)
    if not valid.any():
        return None, float(np.sqrt((over ** 2).mean()))
    return np.maximum(heights.max(axis=1), 0.5), float(np.sqrt((over ** 2).mean()))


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
    bundles = [T.field_rays(lens, fx, fy, grid, py, px, start_z=T.start_z(lens)) for fx, fy in fields]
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


def foci(lens, tracer, spec, py, px):
    """Per meridian, the tangential and sagittal focus z (mm) of a narrow bundle at each of
    calibrate.CURVE_FIELDS of the gate, measured as calibrate.Probe.foci does, so that the
    astigmatism and the field curvature turn-back the merit penalises are those --check measures.
    A bundle that does not get through gives NaN for both."""
    ty, tx = spec.gate[1] / 2 / py["efl"], spec.gate[0] / 2 / px["efl"]
    p0 = ASTIG_PUPIL
    bundles, axes = [], []
    for m in "yx":
        t_axis = 1 if m == "y" else 0
        grid = np.zeros((5, 2))
        grid[1, t_axis], grid[2, t_axis] = p0, -p0
        grid[3, 1 - t_axis], grid[4, 1 - t_axis] = p0, -p0
        for f in C.CURVE_FIELDS:
            bundles.append(T.field_rays(lens, f * tx if m == "x" else 0.0, f * ty if m == "y" else 0.0, grid, py, px, start_z=T.start_z(lens)))
            axes.append(t_axis)
    P = np.concatenate(aimed(tracer, bundles, "foci"))
    D = np.concatenate([D for _, D in bundles])
    p, d, valid, _ = tracer.trace(P, D, np.full(len(P), len(tracer.wavelengths) // 2), py["backFocusZ"])
    out = {"y": [], "x": []}
    for k, t_axis in enumerate(axes):
        m = "y" if k < len(C.CURVE_FIELDS) else "x"
        q, e, v = p[5 * k + 1:5 * k + 5], d[5 * k + 1:5 * k + 5], valid[5 * k + 1:5 * k + 5]
        if not v.all():
            out[m].append((math.nan, math.nan))
            continue
        z = []
        for a, b, axis in ((0, 1, t_axis), (2, 3, 1 - t_axis)):
            slope = e[a, axis] / e[a, 2] - e[b, axis] / e[b, 2]
            z.append(float(-(q[a, axis] - q[b, axis]) / slope) if abs(slope) > 1e-15 else math.inf)
        out[m].append(tuple(z))
    return out


def astigmatism_of(focus):
    """Tangential minus sagittal focus (mm) at ASTIG_FIELDS of the gate along y, then along x, from
    foci(). A bundle that does not get through gives ASTIG_LOST."""
    out = []
    for m in "yx":
        by_field = dict(zip(C.CURVE_FIELDS, focus[m]))
        for f in ASTIG_FIELDS:
            t, s = by_field[f]
            out.append(float(np.clip(t - s, -ASTIG_LOST, ASTIG_LOST)) if math.isfinite(t) and math.isfinite(s) else ASTIG_LOST)
    return out


def astigmatism(lens, tracer, spec, py, px):
    return astigmatism_of(foci(lens, tracer, spec, py, px))


def turn_backs(focus, slack):
    """Per meridian, how far the tangential and then the sagittal focus-against-field curve turns
    back past slack (mm), as --check's calibrate.monotonic judges it; zero within the slack."""
    return {m: [min(C.turn_back([c[i] for c in focus[m]], slack), ASTIG_LOST) for i in (0, 1)] for m in "yx"}


def distortions(lens, tracer, spec, py, px, tag=None):
    """Percent distortion of the chief ray at spec.distortion_field() of the gate's half height (y)
    and half width (x), each on its own meridian's paraxial image plane at infinity: the real
    image height over efl * tan(field angle), less one."""
    f = spec.distortion_field()
    ty, tx = f * spec.gate[1] / 2 / py["efl"], f * spec.gate[0] / 2 / px["efl"]
    meridians = spec.meridians()
    bundles = [T.field_rays(lens, tx if m == "x" else 0.0, ty if m == "y" else 0.0, np.zeros((1, 2)), py, px, start_z=T.start_z(lens)) for m in meridians]
    P = aimed(tracer, bundles, tag) if tag else T.aim(tracer, bundles)
    w = len(tracer.wavelengths) // 2
    out = {}
    for m, p, (_, D) in zip(meridians, P, bundles):
        p_ = py if m == "y" else px
        hit, _, valid, _ = tracer.trace(p, D, [w], p_["backFocusZ"])
        axis, ideal = (1, p_["efl"] * ty) if m == "y" else (0, p_["efl"] * tx)
        out[m] = float(np.clip(100 * (hit[0, axis] / ideal - 1), -DISTORTION_LOST, DISTORTION_LOST)) if valid[0] else DISTORTION_LOST
    return out


def make_holds(lens, spec):
    """spec.holds from the spec's holdSag entries, against the working system as it stands."""
    out = []
    for h in spec.hold_specs:
        i = int(h["surface"]) - 1
        if not 0 <= i < len(lens.surfaces):
            raise SystemExit("reconstruct.py: holdSag on surface %d, which the working system does not have" % (i + 1))
        out.append((i, float(h["rMax"]), float(h["tol"]), float(h.get("weight", 1.0)), copy.deepcopy(lens.surfaces[i])))
    return out


def sag_departures(lens, holds):
    """Per hold, the surface's sag minus the held seed's at HOLD_SAMPLES radii out to rMax, along y
    and then along x (mm)."""
    out = []
    for i, r_max, _, _, seed in holds:
        r = r_max * np.arange(1, HOLD_SAMPLES + 1) / HOLD_SAMPLES
        s, zero = lens.surfaces[i], np.zeros(HOLD_SAMPLES)
        out.append(np.concatenate([T.surface_sag(s, zero, r) - T.surface_sag(seed, zero, r), T.surface_sag(s, r, zero) - T.surface_sag(seed, r, zero)]))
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
    terms = spec.distortion_terms()
    n_res = 8 + len(spec.coverage_targets()) + 5 + 5 + 2 * len(ASTIG_FIELDS) + 4 + 2 * len(lens.surfaces) - 1 + len(cauchy) + 2 * HOLD_SAMPLES * len(spec.holds) + len(terms)
    with np.errstate(all="ignore"):
        py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        if py is None or px is None or py["efl"] <= 0 or px["efl"] <= 0 or lens.stop < 0:
            return np.full(n_res, FAIL), None
        solve_stop(lens, spec.fnum)
        py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        tracer = T.Tracer(lens, spec.wavelengths, spec.vendor, cauchy)
        gap, corner = covered(lens, tracer, spec, py, px)
        rim, lost_rim = rims(lens, tracer, spec, py, px, corner)
        if rim is None:
            return np.full(n_res, FAIL), None
        spot, lost = spots(lens, tracer, spec, py, px, py["backFocusZ"], rim)
        focus = foci(lens, tracer, spec, py, px)
        distortion = distortions(lens, tracer, spec, py, px, "distortion")
    astig = astigmatism_of(focus)
    turn = turn_backs(focus, criteria(spec)["curvatureSlack"])
    f = spec.efl
    squeeze = py["efl"] / px["efl"]
    length = lens.total_track() + py["bfd"] - spec.flange
    front = 2 * rim[0]
    departures = sag_departures(lens, spec.holds)
    dist_weight = float((spec.distortion or {}).get("weight", w["distortion"]))
    parts = [
        ("efl", [w["efl"] * (py["efl"] - f) / (1e-3 * f)]),
        ("squeeze", [w["squeeze"] * (squeeze - spec.squeeze) / (1e-3 * spec.squeeze)]),
        ("fnum", [w["fnum"] * (py["fNumber"] - spec.fnum) / (1e-3 * spec.fnum)]),
        ("focus", [w["focus"] * (px["backFocusZ"] - py["backFocusZ"]) / (1e-4 * f)]),
        ("bfd", [w["bfd"] * _hinge(spec.bfd_min - py["bfd"]) / 0.01]),
        ("length", [w["length"] * (_hinge(abs(length - spec.length) - LENGTH_BAND * spec.length) / (0.01 * spec.length) if spec.length else 0.0)]),
        ("front", [w["front"] * (_hinge(abs(front - spec.front) - FRONT_BAND * spec.front) / (0.01 * spec.front) if spec.front else 0.0)]),
        ("rays", [w["rays"] * lost_rim / 0.01]),
        ("coverage", [w["coverage"] * x / 0.1 for x in gap]),
        ("rays", [w["rays"] * x / 0.01 for x in lost]),
        ("spot", [w["spot"] * x / 0.01 for x in spot]),
        ("astig", [w["astig"] * x / 0.02 for x in astig]),
        ("curvature", [w["curvature"] * x / 0.01 for m in "yx" for x in turn[m]]),
        ("edge", [w["edge"] * _hinge(-e) / 0.01 for e in edges(lens, rim, spec.frozen)]),
        ("glass", [w["glass"] * glass_distance(lens.surfaces[i], spec.vendor) / 0.01 for i in sorted(cauchy)]),
        # A held zone is free within tol and costs steeply past it, like the length and front bands.
        ("sag", [x for (_, _, tol, weight, _), d in zip(spec.holds, departures) for x in w["sag"] * weight * np.maximum(np.abs(d) - tol, 0.0) / (0.1 * tol)]),
        ("distortion", [dist_weight * (distortion[m] - target) / 0.1 for m, target in terms]),
    ]
    costs, r = {}, []
    for name, values in parts:
        values = np.nan_to_num(np.array(values, dtype=float), nan=FAIL, posinf=FAIL, neginf=-FAIL)
        costs[name] = costs.get(name, 0.0) + 0.5 * float((values ** 2).sum())
        r.append(values)
    report = {
        "efl": py["efl"], "eflX": px["efl"], "squeeze": squeeze, "fnum": py["fNumber"], "bfd": py["bfd"],
        "focusSplit": px["backFocusZ"] - py["backFocusZ"], "length": length, "frontDiameter": front,
        "spots": spot, "astigmatism": astig, "curvatureTurnBack": turn, "rim": rim, "lostRays": max(lost + [lost_rim]),
        "coverageShortfall": [float(x) for x in gap],
        "distortion": distortion, "sagDeparture": [float(np.abs(d).max()) for d in departures],
        "costs": costs,
    }
    return np.concatenate(r), report


def violations(report, spec):
    """The hard constraints a solution misses, by weight name: BFD under bfdMin, length and front
    diameter outside their bands, held sags off the seed's, field curvature turning back past
    --check's curvatureSlack and an image that ends short of the image circle or the frame corner."""
    out = []
    if report is None:
        return out
    if report["bfd"] < spec.bfd_min - 0.05:
        out.append("bfd")
    if spec.length and abs(report["length"] / spec.length - 1) > LENGTH_BAND + BAND_SLACK:
        out.append("length")
    if spec.front and abs(report["frontDiameter"] / spec.front - 1) > FRONT_BAND + BAND_SLACK:
        out.append("front")
    if any(d > h[2] * (1 + BAND_SLACK) for d, h in zip(report["sagDeparture"], spec.holds)):
        out.append("sag")
    if any(x > 0 for m in "yx" for x in report["curvatureTurnBack"][m]):
        out.append("curvature")
    if any(x > 0 for x in report["coverageShortfall"]):
        out.append("coverage")
    return out


# Variables: (kind, surface index) with kind curv, curvx, thick, nd, vd, conic, or a4 to a16 for
# the even-asphere coefficient of r**4 to r**16.

ATTRIBUTES = {"curv": "c", "curvx": "cx", "thick": "t", "nd": "nd", "vd": "vd", "conic": "k"}


def _order(kind):
    return int(kind[1:]) if kind[0] == "a" and kind[1:].isdigit() else None


def get(lens, v):
    kind, i = v
    s = lens.surfaces[i]
    n = _order(kind)
    if n is not None:
        j = n // 2 - 1
        return s.coef[j] if j < len(s.coef) else 0.0
    return getattr(s, ATTRIBUTES[kind])


def put(lens, v, value):
    kind, i = v
    s = lens.surfaces[i]
    n = _order(kind)
    if n is not None:
        j = n // 2 - 1
        if j >= len(s.coef):
            s.coef = list(s.coef) + [0.0] * (j + 1 - len(s.coef))
        s.coef[j] = float(value)
        return
    setattr(s, ATTRIBUTES[kind], float(value))


def rim_radius(lens, i, spec):
    """The radius an asphere term's bound and step are measured at: the surface's clear
    semi-diameter, or a quarter of the focal length when the seed gives none."""
    sd = lens.surfaces[i].sd
    return sd if sd > 0 else 0.25 * spec.efl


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
    if kind == "vd":
        return tuple(b.get("vd", (18.0, 95.0)))
    if kind == "conic":
        return tuple(b.get("conic", CONIC_BOUNDS))
    a = float(b.get("asphereDeparture", ASPHERE_DEPARTURE)) / rim_radius(lens, i, spec) ** _order(kind)
    return -a, a


def scale_for(lens, v, spec):
    """A typical step of the variable, so the trust region treats them alike: for an asphere term,
    the coefficient that departs 0.01 mm at the rim."""
    kind, i = v
    n = _order(kind)
    if n is not None:
        return 0.01 / rim_radius(lens, i, spec) ** n
    return SCALES[kind]


def target_miss(report, spec):
    """How far the worst first-order target is off, in units of --check's tolerance for it."""
    c = criteria(spec)
    return max(
        abs(report["efl"] / spec.efl - 1) / c["efl"],
        abs(report["squeeze"] / spec.squeeze - 1) / c["squeeze"],
        abs(report["fnum"] / spec.fnum - 1) / c["fnum"],
        abs(report["focusSplit"]) / c["focusSplit"],
    )


def losses(before, after, spec):
    """What a stage gave up, from evaluate()'s reports of the lenses it began and ended with: its
    first-order targets, by ending outside --check's tolerance and further off than it began, or its
    spots (see SPOT_LOSS)."""
    if before is None:
        return []
    if after is None:
        return ["targets", "spots"]
    out = []
    if target_miss(after, spec) > max(1.0, target_miss(before, spec)):
        out.append("targets")
    limits = [spot_limit(criteria(spec), f) for f in MERIT_SPOT_FIELDS]
    if max(after["spots"]) > SPOT_LOSS * max(before["spots"]) and any(s > limit for s, limit in zip(after["spots"], limits)):
        out.append("spots")
    return out


def grow(growth, missed):
    """The weight factors of the next constraint stage, by term, from the last stage's."""
    out = dict(growth)
    for k in missed:
        out[k] = min(out.get(k, 1.0) * CONSTRAINT_GROWTH, GROWTH_LIMIT)
    top = max(out.values(), default=1.0)
    if top > 1.0:
        out.update({k: top for k in TARGET_TERMS})
    return out


def optimise(lens, spec, variables, cauchy=()):
    """Least squares on the variables. Length, front diameter and bfdMin act as hard constraints:
    free inside their bands, and when a solve ends outside one, its weight grows and the solve goes
    on from there. A heavy weight from the start would pull the design into the band before the
    image terms have shaped it. A stage that meets a constraint by giving up the targets or the
    spots is undone."""
    if not variables or spec.max_nfev <= 0:
        return lens
    lo, hi = zip(*(bounds_for(lens, v, spec) for v in variables))
    x = np.clip([get(lens, v) for v in variables], lo, hi)
    work = lens.copy()
    phase = "glass phase" if cauchy else "shape phase"
    traced = 0

    def assess(x):
        nonlocal traced
        traced += 1
        for v, value in zip(variables, x):
            put(work, v, value)
        return evaluate(work, spec, cauchy)

    def residuals(x):
        r, report = assess(x)
        if spec.progress and report is not None:
            spec.progress.record(work, 0.5 * float((r ** 2).sum()), cauchy)
        return r

    def solve(x, stage, budget):
        nonlocal traced
        began, traced = time.monotonic(), 0
        if spec.progress:
            spec.progress.begin(phase, stage)
        start = 0.5 * float((residuals(x) ** 2).sum())
        result = least_squares(residuals, x, bounds=(lo, hi), method="trf", x_scale=[scale_for(lens, v, spec) for v in variables], max_nfev=budget, xtol=SOLVE_TOLERANCE, ftol=SOLVE_TOLERANCE, verbose=2 if spec.verbose else 0)
        report = assess(result.x)[1]
        costs = sorted(((v, k) for k, v in report["costs"].items() if v > 0), reverse=True) if report else []
        missed = violations(report, spec)
        print("%s, %s: %d of %d evaluations (%d lenses traced, %.0f s); stopped: %s; cost %.4g -> %.4g (%s)%s" % (
            phase, stage, result.nfev, budget, traced, time.monotonic() - began, result.message.rstrip("."), start, result.cost,
            ", ".join("%s %.3g" % (k, v) for v, k in costs), "; outside: " + ", ".join(missed) if missed else ""), file=sys.stderr, flush=True)
        return result.x, report, result.status

    weights = spec.weights
    try:
        x, report, status = solve(x, "stage 0", spec.max_nfev)
        growth = {}
        for stage in range(1, CONSTRAINT_STAGES + 1):
            missed = violations(report, spec)
            # A constraint stage that ends inside every band but out of evaluations has spent them
            # pulling the design in; the grown weights cost nothing inside the bands, so the solve
            # goes on with them to win back the image quality the pull cost.
            if not missed and (stage == 1 or status != 0):
                break
            grown = grow(growth, missed)
            if grown == growth and status != 0:
                break
            growth = grown
            spec.weights = {k: v * growth.get(k, 1.0) for k, v in weights.items()}
            name = "stage %d" % stage
            y, after, status = solve(x, name, max(spec.max_nfev // 2, 20))
            lost = losses(report, after, spec)
            if lost:
                print("%s, %s: rejected, as it lost the %s; keeping the lens it began with" % (phase, name, " and the ".join(lost)), file=sys.stderr, flush=True)
                break
            x, report = y, after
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
    """The spec's variables; surface numbers are the .zmx's (1-based) in the working system. A
    surface given a conic or asphere variable becomes EVENASPH, as a STANDARD surface traces as a
    sphere whatever its conic. A glass the spec fixes by nd and Vd is left out of the glass phase."""
    spec_vars = spec.data.get("variables", {})
    out = []
    for kind in ("curv", "curvx", "thick", "conic"):
        out += [(kind, int(n) - 1 + offset) for n in spec_vars.get(kind, [])]
    for key, orders in sorted(spec_vars.get("asphere", {}).items(), key=lambda kv: int(kv[0])):
        out += [("a%d" % o, int(key) - 1 + offset) for o in sorted(orders)]
    glass = [int(n) - 1 + offset for n in spec_vars.get("glass", [])]
    n = len(lens.surfaces)
    for kind, i in out + [("glass", i) for i in glass]:
        if not 0 <= i < n:
            raise SystemExit("reconstruct.py: %s variable on surface %d, which the working system does not have" % (kind, i + 1))
        if kind == "glass" and not lens.surfaces[i].is_glass:
            raise SystemExit("reconstruct.py: glass variable on surface %d, which is followed by air" % (i + 1))
        if kind == "thick" and i == n - 1:
            raise SystemExit("reconstruct.py: thick variable on the last surface; the back focus is solved, not optimised")
        if kind == "conic" or _order(kind) is not None:
            s = lens.surfaces[i]
            if s.kind not in ("STANDARD", "EVENASPH"):
                raise SystemExit("reconstruct.py: %s variable on surface %d, a %s surface; conics and aspheres need STANDARD or EVENASPH" % (kind, i + 1, s.kind))
            s.kind = "EVENASPH"
    glass = [i for i in glass if i not in spec.fixed_glass]
    return out, glass


def find_glass(name, vendor):
    """A catalogue glass by name, or by "<vendor>:<name>"; a bare name sold by several vendors
    resolves to the spec's glassVendor."""
    want_vendor, _, want = name.rpartition(":")
    matches = [g for g in T.catalogue().glasses if g["name"] == want and (not want_vendor or g["vendor"] == want_vendor)]
    if not matches:
        raise SystemExit("reconstruct.py: glass %r is not in the catalogue" % name)
    own = [g for g in matches if g["vendor"] == vendor]
    if own:
        return own[0]
    if len({(g["nd"], g["vd"]) for g in matches}) > 1:
        raise SystemExit("reconstruct.py: glass %r is sold by %s; name one as <vendor>:%s" % (name, ", ".join(sorted({g["vendor"] for g in matches})), want))
    return matches[0]


def apply_glass(lens, spec):
    """Sets the media the spec's "glass" names, numbered in the working system."""
    spec.fixed_glass, spec.glass_notes = set(), []
    for key, g in sorted(spec.data.get("glass", {}).items(), key=lambda kv: int(kv[0])):
        i = int(key) - 1
        if not 0 <= i < len(lens.surfaces) or not lens.surfaces[i].is_glass:
            raise SystemExit("reconstruct.py: glass for surface %d, which is not followed by glass in the working system" % (i + 1))
        s = lens.surfaces[i]
        if isinstance(g, str):
            found = find_glass(g, spec.vendor)
            s.nd, s.vd, s.glass = found["nd"], found["vd"], found["name"]
            continue
        s.nd, s.vd, s.glass = float(g["nd"]), float(g["vd"]), ""
        spec.fixed_glass.add(i)
        spec.glass_notes.append("surface %d %snd %g, Vd %g" % (i + 1, g["label"] + " " if g.get("label") else "", s.nd, s.vd))


def run_phases(lens, spec, variables, glass):
    spec.holds = make_holds(lens, spec)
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
        bundles = [T.field_rays(lens, f * tx, 0.0, grid, py, px, start_z=T.start_z(lens)) for f in fractions]
        bundles += [T.field_rays(lens, 0.0, f * ty, grid, py, px, start_z=T.start_z(lens)) for f in fractions]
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
    apply_glass(lens, spec)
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
    apply_glass(lens, spec)
    variables, glass = spec_variables(lens, spec)
    if "start" not in spec.data:
        return run_phases(lens, spec, variables, glass)
    # The holds stay on the seed's sag: a start has already used up some of their tolerance.
    spec.holds = make_holds(lens, spec)
    start = T.load(spec.data["start"])
    if len(start.surfaces) != len(lens.surfaces) or start.stop != lens.stop:
        raise SystemExit("reconstruct.py: the start %s has not the seed's surfaces and stop, so the spec's surface numbers do not fit it" % spec.data["start"])
    start.fnum = spec.fnum
    return optimise(start, spec, spec_variables(start, spec)[0])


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
    traced = "Traced: fY %.4g mm, fX %.4g mm, squeeze %.4g, F# %.3g in y, BFD %.4g mm." % (y["efl"], x["efl"], f["squeeze"], y["fNumber"], y["bfd"])
    split = "X/Y focus split %.3g mm at infinity and %.3g mm at %.4g m" % (x["backFocusZ"] - y["backFocusZ"], split, spec.close_focus / 1000)
    if spec.squeeze == 1.0:
        return f, "%s %s; focus is by image-plane shift only." % (traced, split), ""
    # Natron focuses a front anamorphic by its front group, so the split of the image plane moved
    # alone is reported but not recorded.
    return f, traced, "%s with the image plane moved alone." % split


def output_meta(lens, spec, summary):
    """The #META lines: every key the spec's meta gives, in the converter's order, with confidence,
    method, source, efl, fnum and squeeze derived from the spec where its meta leaves them out."""
    m = spec.data["meta"]
    stop_note = "stop: from T-stop, T%g at a T/F ratio of %g" % (spec.data["targets"]["tstop"], spec.data["targets"].get("tfRatio", 1.0)) if "tstop" in spec.data["targets"] else "stop: from F#"
    seed_note = "starting design: " + spec.data["seedCharacter"] if spec.data.get("seedCharacter") else ""
    glass_note = "glass: " + "; ".join(spec.glass_notes) if spec.glass_notes else ""
    values = {
        "confidence": "reconstructed",
        "method": METHODS[spec.data["mode"]],
        "source": ", ".join(spec.data.get("sources", [])),
        "efl": "%g" % spec.efl,
        "fnum": "%g" % T.sig(spec.fnum, 3),
    }
    if spec.squeeze != 1.0:
        values["squeeze"] = "%g" % spec.squeeze
    for key, value in m.items():
        values[key] = value if isinstance(value, str) else "%g" % value
    circle_note = ""
    if spec.stated_circle and spec.image_circle() != spec.stated_circle:
        values["imageCircle"] = "%g" % spec.image_circle()
        circle_note = "image circle: the diagonal of the %gx%g mm frame the lens is checked over, not the published %g mm" % (*spec.frame, spec.stated_circle)
    values["notes"] = "; ".join(x for x in (stop_note, summary, seed_note, glass_note, circle_note, m.get("notes", "")) if x)
    return [(key, values[key]) for key in META_KEYS if key in values]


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


def criteria(spec):
    """--check's plausibility criteria for the spec: DEFAULT_CRITERIA with its "check" overrides. A
    spotMax without a spotMaxEdge holds at the edge too, also for an anamorphic."""
    given = spec.data.get("check", {})
    c = dict(DEFAULT_CRITERIA, **{k: v for k, v in given.items() if k in DEFAULT_CRITERIA})
    if c["spotMaxEdge"] is None:
        anamorphic = spec.squeeze != 1.0 and "spotMax" not in given
        c["spotMaxEdge"] = ANAMORPHIC_SPOT_MAX_EDGE if anamorphic else c["spotMax"]
    return c


def spot_limit(c, field):
    """The largest RMS spot (mm) criteria c allow at this fraction of the gate."""
    return c["spotMaxEdge"] if field == 1.0 else c["spotMax"]


def quality(lens, spec, measured=None, seed=None, reference=None):
    """Plausibility failures of a reconstruction against its spec, its seed and, when the spec's
    "check" names one, a reference lens with the real prescription (calibration only)."""
    c = criteria(spec)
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
    reach = measure_coverage(lens, spec)
    need(reach["shortfall"] <= c["coverage"], "the image ends %.3g mm short of %g%% past (%.4g, %.4g) mm, inside the image circle or the frame" % (reach["distance"], 100 * (C.COVERAGE_MARGIN - 1), *reach["at"]))
    need(reach["cornerLight"] >= c["cornerLight"], "the rims pass %.3f of the on-axis light at the frame corner, under %g" % (reach["cornerLight"], c["cornerLight"]))
    for k in "yx":
        for f, a, b in zip(C.SPOT_FIELDS, m["spot"][k], s["spot"][k]):
            need(math.isfinite(a), "no %s spot at field %g: the bundle does not get through" % (k, f))
            need(not a > max(c["spotRatio"] * b, c["spotRatioAbove"]), "%s RMS spot %.4f mm at field %g is over %g x the seed's %.4f" % (k, a, f, c["spotRatio"], b))
            limit = spot_limit(c, f)
            need(not a > limit, "%s RMS spot %.4f mm at field %g is over %g mm" % (k, a, f, limit))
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
    if c["distortion"] is not None:
        measured_distortion = measure_distortion(lens, spec)
        for k, target in spec.distortion_terms():
            d = measured_distortion[k]
            need(abs(d - target) <= c["distortion"], "%s distortion %+.3g%% at field %g is more than %g%% off its target %+g%%" % (k, d, spec.distortion_field(), c["distortion"], target))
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


def measure_coverage(lens, spec):
    return C.measure_coverage(lens, spec.frame, spec.image_circle(), spec.vendor)


def measure_distortion(lens, spec):
    """distortions() of a finished lens, whose stop is already sized."""
    with np.errstate(all="ignore"):
        py, px = T.paraxial(lens, "y"), T.paraxial(lens, "x")
        return distortions(lens, T.Tracer(lens, spec.wavelengths, spec.vendor), spec, py, px)


class Terminated(BaseException):
    """SIGTERM arrived. Not an Exception, so nothing between the handler and main() swallows it."""


def write_atomic(path, text):
    """Replaces path in one step, so a kill in the middle of a write leaves the last whole file."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(text)
    os.replace(temporary, path)


class Progress:
    """Keeps the best lens of the solve in hand and writes it to path every SAVE_INTERVAL seconds."""

    def __init__(self, spec, path):
        self.spec, self.path = spec, path
        self.best = None
        self.evaluations = 0
        self.phase, self.stage, self.cost = "", "", math.inf
        self.saved, self.changed = time.monotonic(), False

    def begin(self, phase, stage):
        """Costs compare only within a stage, as its weights differ from the last one's. The last
        stage's best stays until this one's first lens, which starts from it."""
        self.phase, self.stage, self.cost = phase, stage, math.inf

    def record(self, lens, cost, cauchy):
        self.evaluations += 1
        if cost < self.cost:
            self.cost = cost
            self.best = (lens.copy(), sorted(cauchy), "%s, %s, cost %.4g" % (self.phase, self.stage, cost))
            self.changed = True
        if self.changed and time.monotonic() - self.saved >= SAVE_INTERVAL:
            self.save()

    def save(self):
        """Writes the best lens; returns False when there is none that still traces once its glass
        is snapped to the catalogue."""
        if self.best is None:
            return False
        lens, glasses, where = self.best
        lens = lens.copy()
        # finish() evaluates, and would leave its warm starts behind for the solve: results would
        # then depend on when the clock called for a save.
        aims = dict(_aims)
        try:
            snap_glass(lens, self.spec, glasses)
            if evaluate(lens, self.spec)[1] is None:
                return False
            lens = finish(lens, self.spec)
            lens.name = "PARTIAL reconstruction: %s" % self.spec.data["meta"]["basis"]
            state = "PARTIAL: an unfinished run's best lens after %d evaluations (%s)" % (self.evaluations, where)
            meta = [(k, "%s; %s" % (state, v) if k == "notes" else v) for k, v in output_meta(lens, self.spec, describe(lens, self.spec)[1])]
            write_atomic(self.path, T.write_zmx(lens, meta))
        finally:
            _aims.clear()
            _aims.update(aims)
        self.saved, self.changed = time.monotonic(), False
        return True


def reconstruct_saving(spec, path):
    """reconstruct(), saving its best lens so far to path as it goes and when SIGTERM ends it."""
    def terminate(signum, frame):
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        raise Terminated

    spec.progress = Progress(spec, path)
    previous = signal.signal(signal.SIGTERM, terminate)
    try:
        return reconstruct(spec)
    except Terminated:
        saved = spec.progress.save()
        print("reconstruct.py: terminated; %s" % ("the best lens so far is in %s, marked PARTIAL" % path if saved else "nothing to save yet"), file=sys.stderr)
        raise SystemExit(128 + signal.SIGTERM) from None
    finally:
        signal.signal(signal.SIGTERM, previous)
        spec.progress = None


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
    _, summary, split = describe(lens, spec)
    return lens, output_meta(lens, spec, summary), " ".join(x for x in (summary, split) if x)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("spec")
    parser.add_argument("--out")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--verbose", action="store_true", help="print every iteration of each solve")
    args = parser.parse_args(argv)
    spec = Spec(json.loads(Path(args.spec).read_text()), args.spec)
    spec.verbose = args.verbose
    # Only an explicit --out takes partial results: the default path is a shipped lens.
    lens, meta, summary = reconstruct_saving(spec, Path(args.out)) if args.out else reconstruct(spec)
    out = Path(args.out) if args.out else T.REPO / "tools" / "optics" / "patent-lenses" / spec.data["vendor"] / (spec.data["name"] + ".zmx")
    write_atomic(out, T.write_zmx(lens, meta))
    if not args.quiet:
        _, report = evaluate(lens.copy(), spec)
        print("%s\n%s" % (out, summary))
        print("RMS spot (mm) at 0, 0.7y, 1.0y, 0.7x, 1.0x: %s" % ", ".join("%.4f" % s for s in report["spots"]))
        print("T - S (mm) at %s of y, then of x: %s" % (", ".join("%g" % f for f in ASTIG_FIELDS), ", ".join("%.3f" % a for a in report["astigmatism"])))
        print("field curvature turn-back past the slack (mm), T/S: y %.3f/%.3f, x %.3f/%.3f" % tuple(report["curvatureTurnBack"]["y"] + report["curvatureTurnBack"]["x"]))
        print("length %.4g mm, front clear diameter %.4g mm" % (report["length"], report["frontDiameter"]))
        for (i, r_max, tol, _, _), d in zip(spec.holds, report["sagDeparture"]):
            print("surface %d sag departs %.4g mm from the seed's within %g mm of the axis (tol %g)" % (i + 1, d, r_max, tol))
    if args.check:
        written = T.load(out)
        problems = check(out, written, spec)
        problems += quality(written, spec)
        if not args.quiet:
            reach = measure_coverage(written, spec)
            print("coverage: %.3g mm short of the %g mm image circle and the %gx%g mm frame; corner light %.2f of the axis" % (reach["distance"], spec.image_circle(), *spec.frame, reach["cornerLight"]))
            d = measure_distortion(written, spec)
            targets = dict(spec.distortion_terms())
            print("distortion at %g of the gate: %s" % (spec.distortion_field(), ", ".join("%s %+.3f%%%s" % (k, d[k], " (target %+g%%)" % targets[k] if k in targets else "") for k in spec.meridians())))
        if problems:
            print("check failed:\n  " + "\n  ".join(problems), file=sys.stderr)
            return 1
        if not args.quiet:
            print("check: trace_lens agrees within %.1f%%; plausibility criteria met" % (100 * CHECK_TOLERANCE))
    return 0


if __name__ == "__main__":
    sys.exit(main())
