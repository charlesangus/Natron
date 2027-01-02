"""Numpy lens model and tracer that mirrors Natron's optics engine (Engine/Optics).

Coordinates follow Engine/Optics/Prescription.h: mm, light along +z, first vertex at z = 0. The
paraxial trace mirrors Paraxial.cpp and the real-ray trace mirrors Trace.cpp, including its Newton
iteration limits, so the two agree to rounding; tools/optics/trace_lens.cpp is the authority and
the tests compare against it. Glass data is the engine's own Gui/Resources/Optics/glass.json.
"""

import copy
import gzip
import json
import math
import os
import re
import subprocess
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[3]
GLASS_JSON = REPO / "Gui" / "Resources" / "Optics" / "glass.json"
ARCHIVE = REPO / "Gui" / "Resources" / "Optics" / "lenses.zmx.gz"
WAVELENGTH_D = 587.5618
DEFAULT_WAVELENGTHS = (486.1327, WAVELENGTH_D, 656.2725)
GLASS_MATCH_TOLERANCE = 0.1
TYPES = ("STOP", "STANDARD", "EVENASPH", "CYLINDER_X", "CYLINDER_Y", "BICONICX", "TOROIDAL")
UNITS = {"MM": 1.0, "CM": 10.0, "IN": 25.4, "INCH": 25.4, "METER": 1000.0}

# Trace.cpp's Newton and rounding tolerances; matching them keeps the two tracers in step.
BEHIND_TOLERANCE = 1e-9
ASPHERE_ITERATIONS = 12
ASPHERE_TOLERANCE = 1e-7


def bundled_vendors():
    text = (REPO / "Engine" / "Optics" / "Glass.cpp").read_text()
    match = re.search(r"bundledGlassVendors\(\)\s*\{[^{]*\{([^}]*)\}", text)
    return re.findall(r'"([^"]+)"', match.group(1))


class Catalogue:
    def __init__(self, path=GLASS_JSON):
        self.glasses = json.loads(Path(path).read_text())["glasses"]

    @staticmethod
    def ior(glass, wavelength_nm):
        c = glass["coefficients"]
        if not c:
            return glass["nd"]
        w = np.asarray(wavelength_nm, dtype=float) * 1e-3
        w2 = w * w
        total = c[0]
        for b, k in zip(c[1::2], c[2::2]):
            if glass["formula"] == 1:
                total = total + b * w2 / (w2 - k * k)
            elif glass["formula"] == 2:
                total = total + b * w2 / (w2 - k)
            else:
                total = total + b * np.power(w, k)
        n2 = total if glass["formula"] == 3 else total + 1.0
        return np.where(n2 > 0, np.sqrt(np.maximum(n2, 0)), glass["nd"])

    def find_any(self, name):
        return next((g for g in self.glasses if g["name"] == name), None)

    def nearest(self, vendor, nd, vd):
        best, score = None, math.inf
        for g in self.glasses:
            if g["vendor"] != vendor:
                continue
            s = (1 - g["nd"] / nd) ** 2 + (1 - g["vd"] / vd) ** 2
            if s < score:
                best, score = g, s
        return best, math.sqrt(score)


_catalogue = None


def catalogue():
    global _catalogue
    if _catalogue is None:
        _catalogue = Catalogue()
    return _catalogue


def abbe_for(nd):
    return max(22.0, min(66.0, 64.0 - 135.0 * (nd - 1.517)))


def cauchy_ior(nd, vd, wavelength_nm):
    if nd <= 1 or vd <= 0:
        return np.full_like(np.asarray(wavelength_nm, dtype=float), 1.0 if nd <= 0 else nd)
    ld, lf, lc = 0.5876, 0.4861, 0.6563
    w = np.asarray(wavelength_nm, dtype=float) * 1e-3
    b = ((nd - 1) / vd) / (1 / (lf * lf) - 1 / (lc * lc))
    return nd + b * (1 / (w * w) - 1 / (ld * ld))


def medium_ior(nd, vd, wavelengths, vendor="Schott", cauchy=False):
    """Glass.cpp matchGlass + Dispersion::ior. cauchy=True skips the catalogue, giving a smooth
    function of (nd, Vd) for optimising glass continuously."""
    w = np.asarray(wavelengths, dtype=float)
    if nd <= 1:
        return np.ones_like(w)
    target = max(1.0, vd if vd > 0 else abbe_for(nd))
    if not cauchy:
        g, distance = catalogue().nearest(vendor, nd, target)
        if g is not None and distance <= GLASS_MATCH_TOLERANCE:
            return Catalogue.ior(g, w) + (nd - Catalogue.ior(g, WAVELENGTH_D))
    return cauchy_ior(nd, target, w)


@dataclass
class Surface:
    kind: str = "STANDARD"
    c: float = 0.0
    t: float = 0.0
    sd: float = 0.0
    k: float = 0.0
    coef: list = field(default_factory=list)
    nd: float = 1.0
    vd: float = 0.0
    cx: float = 0.0
    kx: float = 0.0
    rot: float = 0.0
    glass: str = ""

    @property
    def is_glass(self):
        return self.nd > 1


@dataclass
class Lens:
    surfaces: list
    name: str = ""
    fnum: float = 0.0
    image_distance: float = None
    meta: list = field(default_factory=list)

    @property
    def stop(self):
        return next((i for i, s in enumerate(self.surfaces) if s.kind == "STOP"), -1)

    def vertices(self):
        return np.concatenate([[0.0], np.cumsum([s.t for s in self.surfaces[:-1]])])

    def total_track(self):
        return float(self.vertices()[-1])

    def copy(self):
        return copy.deepcopy(self)

    def scaled(self, factor):
        out = self.copy()
        for s in out.surfaces:
            s.c /= factor
            s.cx /= factor
            s.rot *= factor
            s.t *= factor
            s.sd *= factor
            s.coef = [a * factor ** (1 - (2 * i + 2)) for i, a in enumerate(s.coef)]
        if out.image_distance is not None:
            out.image_distance *= factor
        return out


def _number(text):
    if text.upper() in ("INFINITY", "INF"):
        return math.inf
    return float(text)


def parse_zmx(text):
    """The subset of Engine/Optics/ZemaxParser.cpp the patent lenses use, with the same rules for
    the object surface, the image surface and bare glass names."""
    meta, name, fnum, scale = [], "", 0.0, 1.0
    pending, current = [], None
    for raw in text.splitlines():
        if raw.startswith("#META "):
            key, _, value = raw[6:].partition(":")
            meta.append((key.strip(), value.strip()))
            continue
        line = raw.rstrip()
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        indented = line[0] in " \t"
        key, _, rest = line.strip().partition(" ")
        parts = rest.split()
        if key == "SURF":
            current = {"n": int(parts[0]), "s": Surface(), "typed": False, "parm": {}}
            pending.append(current)
            continue
        if current is not None and not indented:
            current = None
        if current is None:
            if key == "UNIT":
                scale = UNITS[parts[0]]
            elif key == "NAME":
                name = rest.strip()
            elif key == "FNUM":
                fnum = float(parts[0])
            continue
        s = current["s"]
        if key == "TYPE" and not current["typed"]:
            if parts[0] not in TYPES:
                raise ValueError("unsupported surface type %s" % parts[0])
            s.kind, current["typed"] = parts[0], True
        elif key == "STOP" and not current["typed"]:
            s.kind, current["typed"] = "STOP", True
        elif key == "CURV":
            s.c = float(parts[0])
        elif key == "DISZ":
            s.t = _number(parts[0])
        elif key == "GLAS":
            s.glass = parts[0]
            if len(parts) < 4:
                g = catalogue().find_any(parts[0])
                if g is None:
                    raise ValueError("glass %s is not in the catalogue" % parts[0])
                s.nd, s.vd = g["nd"], g["vd"]
            else:
                s.nd = float(parts[3])
                s.vd = float(parts[4]) if len(parts) >= 5 else 60.0
        elif key == "DIAM":
            s.sd = float(parts[0])
        elif key == "CONI":
            s.k = float(parts[0])
        elif key == "PARM":
            if int(parts[0]) >= 1 and float(parts[1]) != 0:
                current["parm"][int(parts[0])] = float(parts[1])
    surfaces = []
    for p in pending:
        s = p["s"]
        if p["n"] == 0 or math.isinf(s.t):
            continue
        parm = [p["parm"].get(i, 0.0) for i in range(1, max(p["parm"], default=0) + 1)]
        if s.kind == "EVENASPH":
            s.coef = parm
        elif s.kind == "BICONICX":
            s.cx = 1 / parm[0] if parm and parm[0] else 0.0
            s.kx = parm[1] if len(parm) > 1 else 0.0
        elif s.kind == "TOROIDAL":
            s.rot = parm[0] if parm else 0.0
            s.coef = parm[1:]
        while s.coef and s.coef[-1] == 0:
            s.coef.pop()
        s.c /= scale
        s.cx /= scale
        s.rot *= scale
        s.t *= scale
        s.sd *= scale
        s.coef = [a * scale ** (1 - (2 * i + 2)) for i, a in enumerate(s.coef)]
        surfaces.append(s)
    lens = Lens(surfaces, name, fnum, meta=meta)
    last = surfaces[-1]
    if last.kind == "STANDARD" and last.c == 0 and not last.is_glass:
        lens.image_distance = surfaces[-2].t
        surfaces.pop()
    else:
        lens.image_distance = last.t
    return lens


def archive_text(lens_id):
    """One lens of the bundled archive, by id, as .zmx text."""
    with gzip.open(ARCHIVE, "rt", encoding="utf-8") as f:
        text = f.read()
    blocks = re.split(r"^#LENSID ", text, flags=re.M)
    for block in blocks[1:]:
        head, _, body = block.partition("\n")
        if head.strip() == lens_id:
            return body
    raise KeyError("no lens %s in %s" % (lens_id, ARCHIVE))


def load(path_or_id):
    """A .zmx path (relative to the current directory or the repository) or archive:<id>."""
    if str(path_or_id).startswith("archive:"):
        return parse_zmx(archive_text(str(path_or_id)[len("archive:"):]))
    path = Path(path_or_id)
    if not path.exists():
        path = REPO / path
    return parse_zmx(path.read_text(encoding="utf-8"))


def sig(value, digits=5):
    if value == 0 or not math.isfinite(value):
        return value
    return float("%.*g" % (digits, value))


def fmt(value):
    return "%.10g" % value


def write_zmx(lens, meta=()):
    """Fixed-format .zmx text; the caller rounds the values first."""
    out = ["#META %s: %s" % kv for kv in meta]
    out += ["VERS 161019 507 33785", "MODE SEQ", "NAME %s" % lens.name, "UNIT MM X W X CM MR CPMM"]
    if lens.fnum:
        out.append("FNUM %s 0" % fmt(lens.fnum))
    out += ["SURF 0", "  TYPE STANDARD", '  CURV 0.0 0 0 0 0 ""', "  DISZ INFINITY"]
    for i, s in enumerate(lens.surfaces):
        out.append("SURF %d" % (i + 1))
        if s.kind == "STOP":
            out += ["  STOP", "  TYPE STANDARD"]
        else:
            out.append("  TYPE %s" % s.kind)
        out.append('  CURV %s 0 0 0 0 ""' % (fmt(s.c) if s.c else "0.0"))
        if s.kind == "BICONICX":
            out.append("  PARM 1 %s" % (fmt(1 / s.cx) if s.cx else "0"))
            out.append("  PARM 2 %s" % fmt(s.kx))
        elif s.kind == "TOROIDAL":
            out.append("  PARM 1 %s" % fmt(s.rot))
            out += ["  PARM %d %s" % (j + 2, fmt(a)) for j, a in enumerate(s.coef)]
        elif s.kind == "EVENASPH":
            out += ["  PARM %d %s" % (j + 1, fmt(a)) for j, a in enumerate(s.coef)]
        if s.k and s.kind != "STOP":
            out.append("  CONI %s" % fmt(s.k))
        t = lens.image_distance if i == len(lens.surfaces) - 1 else s.t
        out.append("  DISZ %s" % fmt(t))
        if s.is_glass:
            out.append("  GLAS %s 1 0 %s %s 0 0 0 0 0 0" % (s.glass or "___BLANK", fmt(s.nd), fmt(s.vd)))
        out.append('  DIAM %s 1 0 0 1 ""' % fmt(s.sd))
    n = len(lens.surfaces) + 1
    out += ["SURF %d" % n, "  TYPE STANDARD", '  CURV 0.0 0 0 0 0 ""', "  DISZ 0", '  DIAM 1 0 0 0 1 ""']
    return "\n".join(out) + "\n"


# Paraxial.cpp


def paraxial_curvature(s, meridian):
    if (s.kind == "CYLINDER_X" and meridian == "x") or (s.kind == "CYLINDER_Y" and meridian == "y"):
        return 0.0
    if s.kind == "BICONICX" and meridian == "x":
        return s.cx
    if s.kind == "TOROIDAL" and meridian == "x":
        return 1 / s.rot if s.rot else 0.0
    c = s.c
    if s.kind in ("EVENASPH", "TOROIDAL") and s.coef:
        c += 2 * s.coef[0]
    return c


def _ynu(lens, power, index, y, nu, end):
    n = len(lens.surfaces)
    for i in range(end):
        before = 1.0 if i == 0 else index[i - 1]
        nu -= y * power[i] * (index[i] - before)
        if i + 1 < end:
            y += lens.surfaces[i].t * nu / index[i]
    if 0 < end < n:
        y += lens.surfaces[end - 1].t * nu / index[end - 1]
    return y, nu


def paraxial(lens, meridian="y", index=None):
    """Paraxial.cpp paraxialFacts; None when the lens does not focus parallel light in the meridian."""
    surfaces = lens.surfaces
    n = len(surfaces)
    if index is None:
        index = [s.nd if s.nd > 1 else 1.0 for s in surfaces]
    power = [paraxial_curvature(s, meridian) for s in surfaces]
    my, mnu = _ynu(lens, power, index, 1.0, 0.0, n)
    if not abs(mnu) > 1e-12:
        return None
    last = float(lens.vertices()[-1])
    f = {"efl": -1 / mnu, "bfd": -my * index[-1] / mnu}
    f["backFocusZ"] = last + f["bfd"]
    _, anu = _ynu(lens, power, index, 0.0, 1.0, n)
    u0 = -mnu / anu if anu else math.inf
    f["frontFocusZ"] = -1 / u0 if math.isfinite(u0) and u0 != 0 else -math.inf
    stop = lens.stop
    if stop >= 0:
        a = _ynu(lens, power, index, 1.0, 0.0, stop)[0]
        b = _ynu(lens, power, index, 0.0, 1.0, stop)[0]
        f["entrancePupilZ"] = b / a
        f["entrancePupilSemiDiameter"] = surfaces[stop].sd / abs(a)
        f["stopMagnification"] = abs(a)
        f["fNumber"] = abs(f["efl"]) / (2 * f["entrancePupilSemiDiameter"]) if surfaces[stop].sd > 0 else 0.0
    return f


def focus_to(lens, distance, meridian="y", index=None):
    """Paraxial.cpp focusTo: z of the image of an axial point distance in front of the entrance pupil."""
    f = paraxial(lens, meridian, index)
    if f is None:
        return None
    object_z = f["entrancePupilZ"] - distance
    if not object_z < f["frontFocusZ"]:
        return None
    if index is None:
        index = [s.nd if s.nd > 1 else 1.0 for s in lens.surfaces]
    power = [paraxial_curvature(s, meridian) for s in lens.surfaces]
    y, nu = _ynu(lens, power, index, 1.0, 1.0 / -object_z, len(lens.surfaces))
    if not nu < 0:
        return None
    return float(lens.vertices()[-1]) - y * index[-1] / nu


def facts(lens, focus=5000.0):
    """The paraxial part of trace_lens's JSON."""
    out = {"totalTrack": lens.total_track(), "surfaces": len(lens.surfaces), "stop": lens.stop}
    for m in ("y", "x"):
        f = paraxial(lens, m)
        if f is not None:
            z = focus_to(lens, focus, m)
            if z is not None:
                f["focusZ"], f["focusShift"] = z, z - f["backFocusZ"]
        out[m] = f
    y, x = out["y"], out["x"]
    out["squeeze"] = y["efl"] / x["efl"] if y and x and abs(x["efl"]) > 1e-12 else None
    return out


def afocal_power(lens, meridian):
    """Optical power of a system in a meridian, 0 for an afocal one."""
    index = [s.nd if s.nd > 1 else 1.0 for s in lens.surfaces]
    power = [paraxial_curvature(s, meridian) for s in lens.surfaces]
    return -_ynu(lens, power, index, 1.0, 0.0, len(lens.surfaces))[1]


def angular_magnification(lens, meridian):
    index = [s.nd if s.nd > 1 else 1.0 for s in lens.surfaces]
    power = [paraxial_curvature(s, meridian) for s in lens.surfaces]
    return _ynu(lens, power, index, 0.0, 1.0, len(lens.surfaces))[1]


# Trace.cpp


def _dot(a, b):
    return np.einsum("ij,ij->i", a, b)


def _normalised(a):
    length = np.sqrt(_dot(a, a))
    return np.where(length[:, None] > 0, a / np.where(length > 0, length, 1)[:, None], a)


def _face(n, d):
    return np.where((_dot(n, d) > 0)[:, None], -n, n)


def _plane(P, D, z, virtual=False):
    ok = D[:, 2] != 0
    t = (z - P[:, 2]) / np.where(ok, D[:, 2], 1)
    if not virtual:
        ok &= ~(t < -BEHIND_TOLERANCE)
    n = np.tile([0.0, 0.0, 1.0], (len(P), 1))
    return P + D * t[:, None], _face(n, D), ok


def _quadric(P, D, cz, radius, mx, my):
    mask = np.array([mx, my, 1.0])
    o = P * mask - np.array([0.0, 0.0, cz])
    d = D * mask
    a = _dot(d, d)
    ok = ~(a < 1e-16)
    a = np.where(ok, a, 1)
    b = _dot(o, d) / a
    c = (_dot(o, o) - radius * radius) / a
    disc = b * b - c
    ok &= ~(disc < 0)
    root = np.sqrt(np.maximum(disc, 0))
    t = np.full(len(P), np.nan)
    for cand in (-b - root, -b + root):
        z = P[:, 2] + D[:, 2] * cand
        good = ok & np.isnan(t) & ~(cand < -BEHIND_TOLERANCE) & ~((z - cz) * radius > 0)
        t = np.where(good, cand, t)
    ok &= ~np.isnan(t)
    p = P + D * np.nan_to_num(t)[:, None]
    n = _normalised(p * mask - np.array([0.0, 0.0, cz]))
    return p, _face(n, D), ok


def asphere_sag(s, r):
    c, r2 = s.c, r * r
    sag = c * r2 / (1 + np.sqrt(np.maximum(0, 1 - (1 + s.k) * c * c * r2))) if c else 0 * r
    poly = 0 * r
    for a in reversed(s.coef):
        poly = poly * r2 + a
    return sag + poly * r2


def asphere_slope(s, r):
    c, r2 = s.c, r * r
    slope = c * r / np.maximum(np.sqrt(np.maximum(0, 1 - (1 + s.k) * c * c * r2)), 1e-9) if c else 0 * r
    poly = 0 * r
    for i in reversed(range(len(s.coef))):
        poly = poly * r2 + (2 * i + 2) * s.coef[i]
    return slope + poly * r


def biconic_sag(s, x, y):
    cx, cy, x2, y2 = s.cx, s.c, x * x, y * y
    num = cx * x2 + cy * y2
    root = np.sqrt(np.maximum(0, 1 - (1 + s.kx) * cx * cx * x2 - (1 + s.k) * cy * cy * y2))
    den = 1 + root
    spread = num / (np.maximum(root, 1e-9) * den * den)
    dx = 2 * cx * x / den + spread * (1 + s.kx) * cx * cx * x
    dy = 2 * cy * y / den + spread * (1 + s.k) * cy * cy * y
    return num / den, dx, dy


def toroidal_sag(s, x, y):
    c, y2 = s.c, y * y
    if c:
        root = np.sqrt(np.maximum(0, 1 - (1 + s.k) * c * c * y2))
        curve, curve_slope = c * y2 / (1 + root), c * y / np.maximum(root, 1e-9)
    else:
        curve, curve_slope = 0 * y, 0 * y
    poly, poly_slope = 0 * y, 0 * y
    for i in reversed(range(len(s.coef))):
        poly = poly * y2 + s.coef[i]
        poly_slope = poly_slope * y2 + (2 * i + 2) * s.coef[i]
    curve = curve + poly * y2
    curve_slope = curve_slope + poly_slope * y
    if s.rot == 0:
        return curve, 0 * x, curve_slope
    rho = s.rot - curve
    root = np.sqrt(np.maximum(0, rho * rho - x * x))
    side = 1.0 if s.rot > 0 else -1.0
    floor = np.maximum(root, 1e-9)
    return s.rot - side * root, side * x / floor, side * rho * curve_slope / floor


def surface_sag(s, x, y):
    """Sag at (x, y) for any surface kind, for edge thicknesses."""
    if s.kind == "BICONICX":
        return biconic_sag(s, x, y)[0]
    if s.kind == "TOROIDAL":
        return toroidal_sag(s, x, y)[0]
    if s.kind == "CYLINDER_X":
        return asphere_sag(Surface(c=s.c), np.abs(y))
    if s.kind == "CYLINDER_Y":
        return asphere_sag(Surface(c=s.c), np.abs(x))
    return asphere_sag(s, np.hypot(x, y))


def _newton(P, D, vz, sag_rates, final_step):
    """Trace.cpp intersectAsphere (final_step False) and intersectFreeform (True), ray by ray."""
    N = len(P)
    ok = D[:, 2] != 0
    dz = np.where(ok, D[:, 2], 1)
    t = np.maximum(1e-6, (vz - P[:, 2]) / dz)
    converged = np.zeros(N, bool)
    active = ok.copy()
    for _ in range(ASPHERE_ITERATIONS):
        if not active.any():
            break
        p = P + D * t[:, None]
        sag, rate = sag_rates(p)
        residual = p[:, 2] - (vz + sag)
        close = np.abs(residual) < ASPHERE_TOLERANCE
        flat = np.abs(rate) < 1e-12
        nxt = t - residual / np.where(flat, 1, rate)
        nxt = np.where(np.abs(nxt - t) > 10, t + np.where(nxt > t, 10.0, -10.0), nxt)
        if final_step:
            done = active & flat
            converged |= done & close
            finish = active & ~flat & close
            converged |= finish
            t = np.where(finish & (nxt >= 1e-6), nxt, t)
            stop = active & ~flat & ~close & (nxt < 1e-6)
            move = active & ~flat & ~close & ~stop
            active &= ~(done | finish | stop)
        else:
            finish = active & close
            converged |= finish
            stop = active & ~close & (flat | (nxt < 1e-6))
            move = active & ~close & ~stop
            active &= ~(finish | stop)
        t = np.where(move, nxt, t)
    p = P + D * t[:, None]
    late = ~converged & ok
    if late.any():
        sag, _ = sag_rates(p)
        converged |= late & (np.abs(p[:, 2] - (vz + sag)) < ASPHERE_TOLERANCE)
    return p, t, converged & ok


def _asphere(P, D, s, vz):
    def rates(p):
        r = np.hypot(p[:, 0], p[:, 1])
        radius_rate = np.where(r > 1e-12, (p[:, 0] * D[:, 0] + p[:, 1] * D[:, 1]) / np.where(r > 1e-12, r, 1), 0)
        return asphere_sag(s, r), D[:, 2] - asphere_slope(s, r) * radius_rate

    p, _, ok = _newton(P, D, vz, rates, False)
    r = np.hypot(p[:, 0], p[:, 1])
    slope = asphere_slope(s, r)
    rs = np.where(r < 1e-12, 1, r)
    n = np.stack([-slope * p[:, 0] / rs, -slope * p[:, 1] / rs, np.ones(len(p))], 1)
    n = np.where((r < 1e-12)[:, None], np.array([0.0, 0.0, 1.0]), _normalised(n))
    return p, _face(n, D), ok


def _freeform(P, D, s, vz):
    f = biconic_sag if s.kind == "BICONICX" else toroidal_sag

    def rates(p):
        sag, dx, dy = f(s, p[:, 0], p[:, 1])
        return sag, D[:, 2] - (dx * D[:, 0] + dy * D[:, 1])

    p, _, ok = _newton(P, D, vz, rates, True)
    _, dx, dy = f(s, p[:, 0], p[:, 1])
    n = _normalised(np.stack([-dx, -dy, np.ones(len(p))], 1))
    return p, _face(n, D), ok


def intersect(s, vz, P, D):
    if s.kind == "EVENASPH":
        return _asphere(P, D, s, vz)
    if s.kind in ("BICONICX", "TOROIDAL"):
        return _freeform(P, D, s, vz)
    if s.c == 0:
        return _plane(P, D, vz)
    radius = 1 / s.c
    mx, my = {"CYLINDER_X": (0.0, 1.0), "CYLINDER_Y": (1.0, 0.0)}.get(s.kind, (1.0, 1.0))
    return _quadric(P, D, vz + radius, radius, mx, my)


# A lost ray costs at least this (mm), so a loss the geometry below cannot measure still counts.
MISS_FLOOR = 0.05
# Converts the total internal reflection deficit, 1 - k in refract(), to mm of overshoot.
TIR_SCALE = 10.0


def miss_overshoot(s, vz, P, D):
    """How far (mm) rays from P along D are from meeting surface s at vertex z vz: past the edge of
    its sphere or cylinder where they cross the vertex plane, or already behind its sag where they
    start, which is a negative edge thickness at their height."""
    x, y = _plane(P, D, vz)[0][:, :2].T
    cx, cy = abs(paraxial_curvature(s, "x")), abs(paraxial_curvature(s, "y"))
    edge = np.maximum(np.abs(x) - (1 / cx if cx else np.inf), np.abs(y) - (1 / cy if cy else np.inf))
    behind = P[:, 2] - (vz + surface_sag(s, P[:, 0], P[:, 1]))
    return np.maximum(np.maximum(np.nan_to_num(edge, nan=0.0, neginf=0.0), np.nan_to_num(behind, nan=0.0)), 0.0) + MISS_FLOOR


def tir_overshoot(d, n, eta):
    cosi = _dot(n, d)
    k = 1 - eta * eta * (1 - cosi * cosi)
    return np.maximum(-k, 0.0) * TIR_SCALE + MISS_FLOOR


def refract(d, n, eta):
    cosi = _dot(n, d)
    k = 1 - eta * eta * (1 - cosi * cosi)
    ok = k >= 0
    out = _normalised(d * eta[:, None] - n * (eta * cosi + np.sqrt(np.maximum(k, 0)))[:, None])
    return out, ok


class Tracer:
    """TraceSystem for sequential rays. media maps a surface index to an (nd, Vd) traced with Cauchy
    dispersion instead of the catalogue match, for glass being optimised."""

    def __init__(self, lens, wavelengths=DEFAULT_WAVELENGTHS, vendor="Schott", cauchy=()):
        self.lens = lens
        self.wavelengths = np.asarray(wavelengths, dtype=float)
        self.vertices = lens.vertices()
        self.ior = np.array([medium_ior(s.nd, s.vd, self.wavelengths, vendor, i in cauchy) for i, s in enumerate(lens.surfaces)])
        # A plane that does not refract may sit behind the surface before it, as a stop printed inside
        # an element's sag does; a ray crosses it wherever it is.
        self.virtual = [
            i > 0 and s.kind in ("STANDARD", "STOP", "EVENASPH") and s.c == 0 and not any(s.coef) and self.vertices[i] < self.vertices[i - 1]
            and (s.kind == "STOP" or np.array_equal(self.ior[i - 1], self.ior[i]))
            for i, s in enumerate(lens.surfaces)
        ]
        if lens.image_distance is not None:
            self.image_z = float(self.vertices[-1] + lens.image_distance)
        else:
            f = paraxial(lens, "y", [s.nd if s.nd > 1 else 1.0 for s in lens.surfaces])
            self.image_z = f["backFocusZ"] if f else float(self.vertices[-1])

    def trace(self, P, D, w, image_z=None, upto=None, overshoot=False, stop_xy=None):
        """Rays from P along D at wavelength indices w. Returns image-plane positions, directions,
        validity and the |xy| at each surface (surfaces x rays, 0 once a ray is lost); with upto, the positions are where
        the rays meet surface upto. With overshoot, a fifth array gives each lost ray's distance
        (mm) from getting through, from miss_overshoot and tir_overshoot, and 0 for the others.
        stop_xy, a (rays, 2) array, is filled with where the rays cross the stop surface."""
        P = np.array(P, dtype=float)
        D = _normalised(np.array(D, dtype=float))
        w = np.asarray(w, dtype=int)
        valid = np.ones(len(P), bool)
        heights = np.zeros((len(self.lens.surfaces), len(P)))
        over = np.zeros(len(P))
        with np.errstate(all="ignore"):
            for i, s in enumerate(self.lens.surfaces):
                if self.virtual[i]:
                    p, n, ok = _plane(P, D, self.vertices[i], virtual=True)
                else:
                    p, n, ok = intersect(s, self.vertices[i], P, D)
                missed = valid & ~ok
                if overshoot and missed.any():
                    over = np.where(missed, miss_overshoot(s, self.vertices[i], P, D), over)
                valid &= ok
                P = np.where(valid[:, None], p, P)
                if i == upto:
                    return P, D, valid, heights
                if stop_xy is not None and i == self.lens.stop:
                    stop_xy[:] = P[:, :2]
                # A ray that misses a steep surface counts at its height on the vertex plane, so a
                # rim that grows past the curvature shows up as a growing height, not a lost ray.
                beyond = np.hypot(*_plane(P, D, self.vertices[i])[0][:, :2].T)
                heights[i] = np.where(valid, np.hypot(P[:, 0], P[:, 1]), np.where(missed, beyond, 0.0))
                n1 = np.ones(len(P)) if i == 0 else self.ior[i - 1][w]
                n2 = self.ior[i][w]
                bend = n1 != n2
                d, ok = refract(D, n, n1 / n2)
                if overshoot:
                    over = np.where(valid & bend & ~ok, tir_overshoot(D, n, n1 / n2), over)
                valid &= ok | ~bend
                D = np.where((bend & valid)[:, None], d, D)
            p, _, ok = _plane(P, D, self.image_z if image_z is None else image_z)
        if overshoot:
            over = np.where(valid & ~ok, MISS_FLOOR, over)
        valid &= ok
        if overshoot:
            return p, D, valid, heights, over
        return p, D, valid, heights


def pupil_grid(rings=4):
    """Fixed polar sampling of the unit disc: the centre plus rings of 6 k points, area-weighted."""
    pts = [(0.0, 0.0)]
    for k in range(1, rings + 1):
        r = k / rings
        for j in range(6 * k):
            a = 2 * math.pi * j / (6 * k)
            pts.append((r * math.cos(a), r * math.sin(a)))
    return np.array(pts)


def start_z(lens):
    """A start plane in front of every point of the first surface that the beam can reach, so that a
    rim larger than the seed's does not start rays behind a concave front."""
    s = lens.surfaces[0]
    c = max(abs(paraxial_curvature(s, "x")), abs(paraxial_curvature(s, "y")))
    return -(1 / c if c else 0.0) - max(s.sd, 1.0) - 1.0


def field_rays(lens, tan_x, tan_y, grid, py_=None, px_=None, start_z=None):
    """Rays at field tangents (tan_x, tan_y) filling each meridian's paraxial entrance pupil."""
    py_ = py_ or paraxial(lens, "y")
    px_ = px_ or paraxial(lens, "x")
    if start_z is None:
        start_z = -max(lens.surfaces[0].sd, 1.0) - 1.0
    ex, ey = px_["entrancePupilSemiDiameter"], py_["entrancePupilSemiDiameter"]
    zx, zy = px_["entrancePupilZ"], py_["entrancePupilZ"]
    x = grid[:, 0] * ex + tan_x * (start_z - zx)
    y = grid[:, 1] * ey + tan_y * (start_z - zy)
    P = np.stack([x, y, np.full(len(grid), start_z)], 1)
    D = np.tile([tan_x, tan_y, 1.0], (len(grid), 1))
    return P, D


def _aim_chief(tracer, P0, D0, offset, iterations):
    """Newton steps on the sideways offsets of chief rays (P0, D0) towards the stop centre, stopping
    early once every ray is within AIM_CONVERGED of it. Returns the offsets and the per-ray miss at
    the stop (inf when the ray does not reach it)."""
    k = len(P0)
    P3 = np.repeat(P0, 3, axis=0)
    D3 = np.repeat(D0, 3, axis=0)
    w = np.full(3 * k, len(tracer.wavelengths) // 2)
    step = np.tile([[0.0, 0.0], [1e-3, 0.0], [0.0, 1e-3]], (k, 1))
    offset = offset.copy()
    for _ in range(iterations):
        probe = P3.copy()
        probe[:, :2] += np.repeat(offset, 3, axis=0) + step
        hit, _, ok, _ = tracer.trace(probe, D3, w, upto=tracer.lens.stop)
        hit = hit[:, :2].reshape(k, 3, 2)
        ok = ok.reshape(k, 3).all(axis=1)
        r = hit[:, 0]
        miss = np.where(ok, np.hypot(r[:, 0], r[:, 1]), np.inf)
        if (miss < AIM_CONVERGED).all():
            return offset, miss
        J = np.stack([hit[:, 1] - hit[:, 0], hit[:, 2] - hit[:, 0]], axis=2) / 1e-3
        det = J[:, 0, 0] * J[:, 1, 1] - J[:, 0, 1] * J[:, 1, 0]
        ok &= np.abs(det) > 1e-12
        safe = np.where(ok, det, 1.0)
        dx = (J[:, 1, 1] * r[:, 0] - J[:, 0, 1] * r[:, 1]) / safe
        dy = (-J[:, 1, 0] * r[:, 0] + J[:, 0, 0] * r[:, 1]) / safe
        offset -= np.where(ok[:, None], np.stack([dx, dy], 1), 0.0)
    probe = P0.copy()
    probe[:, :2] += offset
    hit, _, ok, _ = tracer.trace(probe, D0, np.full(k, len(tracer.wavelengths) // 2), upto=tracer.lens.stop)
    return offset, np.where(ok, np.hypot(hit[:, 0], hit[:, 1]), np.inf)


# Converged chief rays cross the stop this close (mm) to its centre. It is far below what the
# optimiser's finite differences resolve, so a warm-started aim gives the same rays as a cold one.
AIM_CONVERGED = 1e-9
AIM_STEPS = 6


def aim(tracer, bundles, iterations=3, guess=None):
    """Shifts each (P, D) bundle sideways so its first ray (the pupil centre) crosses the stop at
    the axis: real-ray pupil aiming, since an anamorphic attachment's pupil distortion moves the
    real chief ray a long way from the paraxial one at the edge of the field. guess, one sideways
    offset per bundle, is where to start, for example the last solution for a nearby lens.

    The first ray must be the chief ray of a bundle from field_rays, so that scaling its sideways
    start and direction together gives the chief ray of a smaller field. When the guess does not
    reach the stop, the aim starts again from the paraxial pupil, and failing that walks out from
    a small field, each step starting from the last one's offset."""
    P0 = np.array([P[0] for P, _ in bundles], dtype=float)
    D0 = np.array([D[0] for _, D in bundles], dtype=float)
    tolerance = 1e-3 * max(tracer.lens.surfaces[tracer.lens.stop].sd, 1.0)
    zero = np.zeros((len(bundles), 2))
    offset, miss = _aim_chief(tracer, P0, D0, zero if guess is None else np.asarray(guess, dtype=float), iterations + 2)
    lost = np.flatnonzero(~(miss < tolerance))
    if len(lost) and guess is not None:
        o, m = _aim_chief(tracer, P0[lost], D0[lost], zero[lost], iterations)
        offset[lost] = np.where((m < miss[lost])[:, None], o, offset[lost])
        miss[lost] = np.minimum(m, miss[lost])
        lost = lost[~(m < tolerance)]
    if len(lost):
        best = offset[lost].copy()
        guess = np.zeros((len(lost), 2))
        prev = 0.0
        for s in np.arange(1, AIM_STEPS + 1) / AIM_STEPS:
            P, D = P0[lost].copy(), D0[lost].copy()
            P[:, :2] *= s
            D[:, :2] *= s
            start = guess * (s / prev if prev else 0.0)
            o, m = _aim_chief(tracer, P, D, start, iterations + 2)
            guess = np.where((m < tolerance)[:, None], o, start)
            prev = s
        _, m = _aim_chief(tracer, P0[lost], D0[lost], guess, 0)
        offset[lost] = np.where((m < tolerance)[:, None], guess, best)
    out = []
    for (P, _), o in zip(bundles, offset):
        P = P.copy()
        P[:, :2] += o
        out.append(P)
    return out


# trace_lens


def trace_lens_sources():
    names = ["ZemaxParser", "DatParser", "Prescription", "BuiltinLenses", "Paraxial", "Glass", "Trace", "Coating", "PupilTerms"]
    return [REPO / "tools" / "optics" / "trace_lens.cpp"] + [REPO / "Engine" / "Optics" / (n + ".cpp") for n in names]


def trace_lens_binary():
    """$NATRON_TRACE_LENS, or build/trace_lens/trace_lens, compiled when missing or out of date."""
    env = os.environ.get("NATRON_TRACE_LENS")
    if env:
        return Path(env)
    out = REPO / "build" / "trace_lens" / "trace_lens"
    sources = trace_lens_sources()
    headers = list((REPO / "Engine" / "Optics").glob("*.h"))
    if not out.exists() or max(p.stat().st_mtime for p in sources + headers) > out.stat().st_mtime:
        out.parent.mkdir(parents=True, exist_ok=True)
        cmd = ["g++", "-std=c++20", "-O1", "-I."] + [str(p.relative_to(REPO)) for p in sources] + ["-o", str(out)]
        subprocess.run(cmd, cwd=REPO, check=True)
    return out


def run_trace_lens(path, rays=None, focus=5000.0, vendor="Schott"):
    """trace_lens's JSON for a .zmx file; rays is (P, D, wavelengths per ray) to trace as well."""
    cmd = [str(trace_lens_binary()), "--focus", repr(float(focus)), "--vendor", vendor, "--glass", str(GLASS_JSON)]
    with tempfile.TemporaryDirectory() as scratch:
        if rays is not None:
            P, D, wl = rays
            ray_file = Path(scratch) / "rays.txt"
            ray_file.write_text("".join("%r %r %r %r %r %r %r\n" % (float(w), *map(float, p), *map(float, d)) for p, d, w in zip(P, D, wl)))
            cmd += ["--rays", str(ray_file)]
        cmd.append(str(path))
        result = subprocess.run(cmd, capture_output=True, text=True, check=True)
    return json.loads(result.stdout)
