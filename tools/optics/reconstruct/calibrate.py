#!/usr/bin/env python3
"""Measures a lens the way a reconstruction is judged and compares two lenses.

usage: calibrate.py <lens.zmx> [<reference.zmx>] --gate W H [--json <out>]
       calibrate.py --coverage <lens.zmx>...

measure() gives, per meridian, the paraxial facts, the RMS spot at 0, 0.7 and 1.0 of the gate, the
sagittal and tangential focus against field, and the out-of-focus bokeh of a point at infinity with
the lens focused at 5 m: its size, aspect, the light its rims pass (cat's eye) and how bright its
rim is against its centre. Every bundle is clipped by the lens's own rims, as Natron renders it.
compare() reports a lens against a reference in the terms reconstruct.py --check thresholds use.
--coverage reports whether each lens images out to the edge of the image circle and the frame corner
its #META lines state (see coverage()), and exits 1 if one does not.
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

# The lens table is baked focused at this distance (mm).
BAKE_FOCUS = 5000.0
# Coverage is asked for this far past the image circle and the frame corner, for what separates the
# table's sampling from these chief rays: its green wavelength and its best-focus sensor plane.
COVERAGE_MARGIN = 1.01
# Fractions of a target the chief ray is solved at when it does not reach the target itself.
COVERAGE_STEPS = (0.25, 0.5, 0.6, 0.7, 0.8, 0.85, 0.9, 0.95, 1.0)
# A chief ray this far (mm) from getting through halves the credit for the field step it is on.
COVERAGE_SOFTNESS = 1.0
# The least share of the on-axis light the rims may pass at the frame corner.
MIN_CORNER_LIGHT = 0.02
LANDING_CONVERGED = 1e-9
LANDING_TOLERANCE = 1e-5
# A Newton step cut to this fraction without getting closer is at the edge of what images.
SMALLEST_STEP = 0.05
# The walk past the last fraction solved lengthens its step in field tangent by this much after each
# one that images and halves it after one that does not, giving up under this fraction of the first
# step or after this many steps.
WALK_GROWTH = 1.5
WALK_SMALLEST_STEP = 1 / 8
WALK_STEPS = 24
WALK_ITERATIONS = 8
# It also gives up when a straight line through its last step only meets the goal past this field
# tangent (76 degrees): the image position flattens out with the field, so the goal is further still.
WALK_FIELD = 4.0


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


def coverage_targets(frame, circle, spherical):
    """Image positions (mm) a lens has to reach: the edge of its image circle along x, along y and
    between, and the corner of its frame, which a circle stated a little short of the diagonal
    leaves outside. The corner is the third of five, or for a spherical lens the only one."""
    half = np.array(frame, dtype=float) / 2
    diagonal = float(np.hypot(*half))
    radius = circle / 2 if circle else diagonal
    far = max(radius, diagonal)
    if spherical:
        return np.array([[0.0, far]])
    corner = math.atan2(half[1], half[0])
    angles = np.array([0.0, corner / 2, corner, (corner + math.pi / 2) / 2, math.pi / 2])
    out = np.stack([np.cos(angles), np.sin(angles)], 1) * radius
    out[2] *= far / radius
    out[4, 0] = 0.0
    return out


def solve_chief(tracer, targets, image_z, start, iterations=12, steer=None):
    """Newton on each chief ray's position and field tangents (see chief_miss) until it crosses
    the stop centre and lands on its target. A step that loses the ray or misses by more is halved. Returns
    the best rays found and which of them converged.

    With steer, rows of (dx, dy, s), a ray has to land only somewhere on the line from the axis
    through its target, and its field tangents have to come to s along the unit vector (dx, dy)."""
    step = np.array([1e-3, 1e-3, 1e-5, 1e-5])
    n = len(targets)
    q = np.array(start, dtype=float)
    best, error = q.copy(), np.full(n, np.inf)
    move, scale = np.zeros((n, 4)), np.ones(n)
    for _ in range(iterations):
        probe = np.repeat(q[:, None], 5, axis=1)
        probe[:, 1:] += np.diag(step)
        F, valid, _ = chief_miss(tracer, probe.reshape(-1, 4), np.repeat(targets, 5, axis=0), image_z)
        F = F.reshape(n, 5, 4)
        if steer is not None:
            size = np.hypot(targets[:, 0], targets[:, 1])[:, None]
            F[..., 2] = (F[..., 2] * targets[:, 1:] - F[..., 3] * targets[:, :1]) / size
            F[..., 3] = size * ((probe[..., 2:] * steer[:, None, :2]).sum(axis=2) - steer[:, 2:])
        miss = np.where(valid.reshape(n, 5).all(axis=1), np.abs(F[:, 0]).max(axis=1), np.inf)
        better = miss < error
        best[better], error[better] = q[better], miss[better]
        scale = np.where(better, 1.0, 0.5 * scale)
        J = np.transpose(F[better, 1:] - F[better, :1], (0, 2, 1)) / step
        sound = np.isfinite(J).all(axis=(1, 2)) & (np.abs(np.linalg.det(np.where(np.isfinite(J), J, 0.0))) > 1e-12)
        J[~sound] = np.eye(4)
        move[better] = np.where(sound[:, None], -np.linalg.solve(J, F[better, 0][..., None])[..., 0], 0.0)
        if not ((error > LANDING_CONVERGED) & np.isfinite(error) & (scale > SMALLEST_STEP)).any():
            break
        q = best + scale[:, None] * move
    return best, error < LANDING_TOLERANCE


def chief_miss(tracer, q, targets, image_z):
    """Each ray's stop crossing and its landing less its target (mm), whether it gets through, and
    its overshoot when it does not. q holds the ray's crossing of the z = 0 plane and its tangents."""
    z = T.start_z(tracer.lens)
    P = np.column_stack([q[:, 0] + q[:, 2] * z, q[:, 1] + q[:, 3] * z, np.full(len(q), z)])
    D = np.column_stack([q[:, 2], q[:, 3], np.ones(len(q))])
    stop = np.zeros((len(q), 2))
    p, _, valid, _, over = tracer.trace(P, D, np.full(len(q), len(tracer.wavelengths) // 2), image_z, overshoot=True, stop_xy=stop)
    return np.column_stack([stop, p[:, :2] - targets]), valid, over


def chief_bundle(ray, grid, lens, py, px):
    """Parallel rays filling `grid` (in units of each meridian's entrance pupil semi-diameter)
    around one of solve_chief()'s rays."""
    z = T.start_z(lens)
    ox, oy, tx, ty = ray
    P = np.column_stack([ox + tx * z + grid[:, 0] * px["entrancePupilSemiDiameter"], oy + ty * z + grid[:, 1] * py["entrancePupilSemiDiameter"], np.full(len(grid), z)])
    return P, np.tile([tx, ty, 1.0], (len(grid), 1))


def paraxial_chief(targets, py, px):
    tx, ty = targets[:, 0] / px["efl"], targets[:, 1] / py["efl"]
    return np.column_stack([-tx * px["entrancePupilZ"], -ty * py["entrancePupilZ"], tx, ty])


def walk_out(tracer, goal, image_z, f1, q1, f0, q0, ahead):
    """The furthest fraction of each goal, up to 1, the image reaches past f1, and the chief ray
    there. q1 and q0 are the rays at the fractions f1 and f0 < f1, and ahead is a ray towards the
    goal for when f1 is 0.

    Under strong barrel distortion the image position hardly moves with the field angle near the
    edge of the image, so the ray for a position a little further out can be far from the last one
    and Newton on positions fails there. This steps the field tangent instead, and reads off the
    position, which changes slowly."""
    size = np.hypot(goal[:, 0], goal[:, 1])
    far, ray = f1.copy(), q1.copy()
    slope = np.where((f1 > 0)[:, None], q1 - q0, COVERAGE_STEPS[0] * ahead)
    first = np.hypot(slope[:, 2], slope[:, 3])
    slope = slope / np.maximum(first, 1e-9)[:, None]
    step, growth = first.copy(), np.full(len(goal), WALK_GROWTH)
    going = np.isfinite(first) & (first > 0)
    for _ in range(WALK_STEPS):
        k = np.flatnonzero(going)
        if not len(k):
            break
        q = ray[k] + slope[k] * step[k, None]
        along = slope[k, 2:]
        q, ok = solve_chief(tracer, goal[k], image_z, q, WALK_ITERATIONS, np.column_stack([along, (q[:, 2:] * along).sum(axis=1)]))
        F, _, _ = chief_miss(tracer, q, np.zeros((len(k), 2)), image_z)
        f = (F[:, 2:] * goal[k]).sum(axis=1) / size[k] ** 2
        ok &= f > far[k]
        landed = ok & (np.abs(f - 1) * size[k] < LANDING_TOLERANCE)
        past = ok & (f > 1) & ~landed
        short = ok & ~past & ~landed
        # A step past the goal is cut to where a straight line from the ray short of it meets it.
        step[k] *= np.select([past, short], [(1 - far[k]) / np.where(past, f - far[k], 1.0), growth[k]], 0.5)
        growth[k] = np.where(short, WALK_GROWTH, 1.0)
        change = q[short] - ray[k[short]]
        length = np.hypot(change[:, 2], change[:, 3])
        slope[k[short]] = change / length[:, None]
        hopeless = np.zeros(len(k), bool)
        hopeless[short] = np.hypot(q[short, 2], q[short, 3]) + length * (1 - f[short]) / (f[short] - far[k[short]]) > WALK_FIELD
        far[k[short]], ray[k[short]] = f[short], q[short]
        far[k[landed]], ray[k[landed]] = 1.0, q[landed]
        going[k] = ~landed & ~hopeless & (past | (step[k] >= WALK_SMALLEST_STEP * first[k]))
    return far, ray


def coverage(tracer, targets, image_z, py, px, guess=None, reached=None):
    """A score (mm) of how far short of each target the lens's image ends, and the chief ray to each,
    extrapolated from the last field position that images when the target does not.

    The table's rays from any object distance share one chief ray per image position: the ray through
    the stop centre that lands there. So a position bakes exactly when that ray exists, which a gate
    field tangent does not show, as barrel distortion lands it short of the gate's edge.

    When a target has no such ray, the ray is solved for at fractions of the target, then followed
    from the last of those out to where the image ends (see walk_out()). Each fraction past that end
    counts by how far its extrapolated ray is from getting through.
    The shortfall then falls smoothly as the lens opens up, rather than in steps of the fractions,
    and is zero only when the target images. It is far less than the distance itself when the image
    ends close to the target: reached, an array of one entry per target, is filled with the fraction
    of the way to it that the search saw image."""
    n = len(targets)
    if reached is not None:
        reached[:] = 1.0
    gap = np.zeros(n)
    start = paraxial_chief(targets, py, px)
    if guess is not None and len(guess) == n:
        start = guess
    rays, ok = solve_chief(tracer, targets, image_z, start)
    lost = np.flatnonzero(~ok)
    if not len(lost):
        return gap, rays
    goal = targets[lost]
    m = len(lost)
    f1, q1 = np.zeros(m), np.zeros((m, 4))
    f0, q0 = np.zeros(m), np.zeros((m, 4))
    alive, credit, credits = np.ones(m, bool), np.ones(m), []
    for f in COVERAGE_STEPS:
        ahead = np.where((f1 > 0)[:, None], q1 + (q1 - q0) * ((f - f1) / np.maximum(f1 - f0, 1e-9))[:, None], paraxial_chief(f * goal, py, px))
        solved, ok = ahead.copy(), alive.copy()
        if alive.any():
            solved[alive], ok[alive] = solve_chief(tracer, f * goal[alive], image_z, ahead[alive])
        f0, q0 = np.where(ok, f1, f0), np.where(ok[:, None], q1, q0)
        f1, q1 = np.where(ok, f, f1), np.where(ok[:, None], solved, q1)
        alive = ok
        F, valid, over = chief_miss(tracer, ahead, f * goal, image_z)
        over = np.where(valid, np.hypot(F[:, 2], F[:, 3]), over)
        credit = np.where(ok, 1.0, credit / (1 + np.nan_to_num(over, nan=1e3) / COVERAGE_SOFTNESS))
        credits.append(credit)
        rays[lost] = np.where(ok[:, None], solved, ahead)
    end, near = f1.copy(), np.flatnonzero(f1 < 1)
    if len(near):
        end[near], q = walk_out(tracer, goal[near], image_z, f1[near], q1[near], f0[near], q0[near], paraxial_chief(goal[near], py, px))
        there = end[near] >= 1
        near = near[there]
        # Only a ray solved for at the target itself counts as reaching it.
        if len(near):
            solved, ok = solve_chief(tracer, goal[near], image_z, q[there])
            end[near[~ok]] = f1[near[~ok]]
            rays[lost[near[ok]]] = solved[ok]
    steps = np.array(COVERAGE_STEPS)[:, None]
    before = np.vstack([np.zeros((1, 1)), steps[:-1]])
    short = (np.maximum(steps - np.maximum(before, end), 0) * (1 - np.array(credits))).sum(axis=0)
    gap[lost] = short * np.hypot(goal[:, 0], goal[:, 1])
    if reached is not None:
        reached[lost] = end
    return gap, rays


def measure_coverage(lens, frame, circle, vendor="Schott"):
    """The largest coverage shortfall of a finished lens as coverage() scores it, the image position
    it is at, the distance (mm) the image ends short of COVERAGE_MARGIN times that position, and the
    share of the on-axis light the rims pass at the frame corner."""
    with np.errstate(all="ignore"):
        probe = Probe(lens, frame, vendor=vendor)
        image_z = T.focus_to(lens, BAKE_FOCUS, "y")
        spherical = abs(probe.py["efl"] / probe.px["efl"] - 1) < 1e-6
        targets = coverage_targets(frame, circle, spherical)
        reached = np.ones(len(targets))
        gap, _ = coverage(probe.tracer, targets * COVERAGE_MARGIN, image_z, probe.py, probe.px, reached=reached)
        corner = np.array(frame, dtype=float)[None] / 2
        corner_gap, rays = coverage(probe.tracer, corner, image_z, probe.py, probe.px)
        # A wide-angle lens's pupil grows off axis, and the part its rims leave open at the corner can
        # lie wholly outside the paraxial pupil; the stop's own rim bounds the bundle instead.
        grid = 2 * square_grid(61)
        passed = []
        for ray in (np.zeros(4), rays[0]):
            P, D = chief_bundle(ray, grid, lens, probe.py, probe.px)
            passed.append(int(clipped(probe.tracer, P, D, np.full(len(P), len(probe.tracer.wavelengths) // 2), image_z)[2].sum()))
    worst = int(np.argmax(gap))
    return {"shortfall": float(gap[worst]), "distance": float((1 - reached[worst]) * COVERAGE_MARGIN * np.hypot(*targets[worst])), "at": tuple(float(v) for v in targets[worst]), "cornerLight": passed[1] / max(passed[0], 1) if corner_gap[0] == 0 else 0.0}


def stated_coverage(lens):
    """The frame and image circle (mm) a lens's #META lines state, the frame as the square inside
    the circle when only the circle is given."""
    meta = dict(lens.meta)
    circle = float(meta["imageCircle"]) if "imageCircle" in meta else None
    if "frame" in meta:
        return [float(v) for v in meta["frame"].split("x")], circle
    return ([circle / math.sqrt(2)] * 2 if circle else None), circle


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


def report_coverage(paths):
    failed = 0
    for path in paths:
        lens = T.load(path)
        frame, circle = stated_coverage(lens)
        if frame is None:
            print("%s: no imageCircle or frame stated" % path)
            continue
        c = measure_coverage(lens, frame, circle)
        ok = c["shortfall"] == 0 and c["cornerLight"] >= MIN_CORNER_LIGHT
        failed += not ok
        print("%s: %s shortfall %.3f mm at (%.2f, %.2f), corner light %.3f" % (path, "ok" if ok else "FAILS", c["distance"], *c["at"], c["cornerLight"]))
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("lenses", nargs="+", metavar="lens")
    parser.add_argument("--gate", type=float, nargs=2)
    parser.add_argument("--coverage", action="store_true")
    parser.add_argument("--json")
    args = parser.parse_args(argv)
    if args.coverage:
        return report_coverage(args.lenses)
    if args.gate is None or len(args.lenses) > 2:
        parser.error("a comparison takes --gate and one or two lenses")
    args.lens, args.reference = (args.lenses + [None])[:2]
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
