"""Exact flat-SVG geometry: shapes are built from registered lines and circles,
combined with shapely on finely sampled outlines, then refitted to those
primitives so every path is a handful of L and A commands."""
import math
from pathlib import Path

from shapely.geometry import Polygon
from shapely.ops import unary_union

GREY, ORANGE, BLUE = "#999999", "#f28a00", "#1461f7"
SIZE, MARGIN = 512, 26
STEP = math.radians(0.1)
TOL = 2e-3
FAR = 4000.0


class Frame:
    """Maps design coordinates to SVG pixels and holds the primitive registry."""

    def __init__(self, scale=1.0, ox=0.0, oy=0.0, rot=0.0, flip=False):
        self.s, self.ox, self.oy = scale, ox, oy
        self.c, self.sn = math.cos(math.radians(rot)), math.sin(math.radians(rot))
        self.flip = flip
        self.prims = []

    def P(self, x, y):
        if self.flip:
            y = -y
        return (self.ox + self.s * (x * self.c - y * self.sn),
                self.oy + self.s * (x * self.sn + y * self.c))

    def D(self, length):
        return self.s * length

    def add(self, prim):
        for q in self.prims:
            if q[0] == prim[0] and all(abs(a - b) < 1e-7 for a, b in zip(q[1:], prim[1:])):
                return
        self.prims.append(prim)

    def line(self, a, b):
        dx, dy = b[0] - a[0], b[1] - a[1]
        h = math.hypot(dx, dy)
        dx, dy = dx / h, dy / h
        if dx < -1e-12 or (abs(dx) < 1e-12 and dy < 0):
            dx, dy = -dx, -dy
        # Normal form (n, c) makes equal lines compare equal whatever points define them.
        nx, ny = -dy, dx
        self.add(("L", nx, ny, nx * a[0] + ny * a[1]))

    def circle(self, c, r):
        self.add(("C", c[0], c[1], r))


def dist(prim, p):
    if prim[0] == "L":
        return abs(prim[1] * p[0] + prim[2] * p[1] - prim[3])
    return abs(math.hypot(p[0] - prim[1], p[1] - prim[2]) - prim[3])


def poly(F, pts):
    """A straight-edged polygon from pixel points."""
    n = len(pts)
    for i in range(n):
        F.line(pts[i], pts[(i + 1) % n])
    return Polygon(pts)


def grow_convex(F, pts, g):
    """Offset every edge of a convex polygon outward by g, mitred."""
    n = len(pts)
    area = sum(pts[i][0] * pts[(i + 1) % n][1] - pts[(i + 1) % n][0] * pts[i][1]
               for i in range(n))
    sgn = 1.0 if area > 0 else -1.0
    lines = []
    for i in range(n):
        a, b = pts[i], pts[(i + 1) % n]
        dx, dy = b[0] - a[0], b[1] - a[1]
        h = math.hypot(dx, dy)
        nx, ny = sgn * dy / h, -sgn * dx / h
        lines.append(((a[0] + nx * g, a[1] + ny * g), (dx / h, dy / h)))
    out = []
    for i in range(n):
        (p, d), (q, e) = lines[i - 1], lines[i]
        den = d[0] * e[1] - d[1] * e[0]
        t = ((q[0] - p[0]) * e[1] - (q[1] - p[1]) * e[0]) / den
        out.append((p[0] + d[0] * t, p[1] + d[1] * t))
    return poly(F, out)


def disc(F, c, r):
    F.circle(c, r)
    n = int(math.ceil(2 * math.pi / STEP))
    return Polygon([(c[0] + r * math.cos(2 * math.pi * i / n),
                     c[1] + r * math.sin(2 * math.pi * i / n)) for i in range(n)])


def wedge(F, apex, a0, da, grow=0.0):
    """The sector swept from pixel angle a0 through the signed angle da
    (radians, under a full turn), optionally with both sides pushed outward."""
    if grow:
        mid = a0 + da / 2
        back = grow / math.sin(abs(da) / 2)
        apex = (apex[0] - back * math.cos(mid), apex[1] - back * math.sin(mid))
    k = max(8, int(abs(da) / math.radians(20)) + 1)
    pts = [apex]
    for i in range(k + 1):
        a = a0 + da * i / k
        pts.append((apex[0] + FAR * math.cos(a), apex[1] + FAR * math.sin(a)))
    F.line(apex, pts[1])
    F.line(apex, pts[-1])
    return Polygon(pts)


def slab(F, p, d, lo, hi):
    """The strip of points whose offset from p, measured square to the unit
    direction d, lies between lo and hi."""
    nx, ny = -d[1], d[0]
    pts = []
    for off, sgn in ((lo, -1), (lo, 1), (hi, 1), (hi, -1)):
        pts.append((p[0] + nx * off + d[0] * sgn * FAR, p[1] + ny * off + d[1] * sgn * FAR))
    F.line(pts[0], pts[1])
    F.line(pts[2], pts[3])
    return Polygon(pts)


def circle3(p, q, r):
    ax, ay, bx, by, cx, cy = *p, *q, *r
    d = 2 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by))
    ux = ((ax * ax + ay * ay) * (by - cy) + (bx * bx + by * by) * (cy - ay)
          + (cx * cx + cy * cy) * (ay - by)) / d
    uy = ((ax * ax + ay * ay) * (cx - bx) + (bx * bx + by * by) * (ax - cx)
          + (cx * cx + cy * cy) * (bx - ax)) / d
    return (ux, uy), math.hypot(ax - ux, ay - uy)


def _meet(p1, p2, near):
    """The intersection of two primitives closest to `near`."""
    if p1[0] == "L" and p2[0] == "L":
        den = p1[1] * p2[2] - p1[2] * p2[1]
        if abs(den) < 1e-9:
            return near
        return ((p1[3] * p2[2] - p2[3] * p1[2]) / den,
                (p1[1] * p2[3] - p2[1] * p1[3]) / den)
    if p1[0] == "C" and p2[0] == "C":
        (_, x0, y0, r0), (_, x1, y1, r1) = p1, p2
        d = math.hypot(x1 - x0, y1 - y0)
        if d < 1e-9:
            return near
        a = (r0 * r0 - r1 * r1 + d * d) / (2 * d)
        h = math.sqrt(max(0.0, r0 * r0 - a * a))
        mx, my = x0 + a * (x1 - x0) / d, y0 + a * (y1 - y0) / d
        cands = [(mx + h * (y1 - y0) / d, my - h * (x1 - x0) / d),
                 (mx - h * (y1 - y0) / d, my + h * (x1 - x0) / d)]
    else:
        ln, ci = (p1, p2) if p1[0] == "L" else (p2, p1)
        _, nx, ny, c = ln
        _, x0, y0, r = ci
        dd = nx * x0 + ny * y0 - c
        fx, fy = x0 - nx * dd, y0 - ny * dd
        h = math.sqrt(max(0.0, r * r - dd * dd))
        cands = [(fx - ny * h, fy + nx * h), (fx + ny * h, fy - nx * h)]
    return min(cands, key=lambda q: math.dist(q, near))


def _ring_d(F, coords):
    pts = list(coords)[:-1]
    n = len(pts)
    labels = []
    for i in range(n):
        a, b = pts[i], pts[(i + 1) % n]
        m = ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2)
        hit = [k for k, pr in enumerate(F.prims)
               if dist(pr, a) < TOL and dist(pr, b) < TOL and dist(pr, m) < TOL]
        if not hit:
            raise SystemExit(f"edge off every primitive: {a} {b}")
        # A short chord between two crossings can sit on several primitives;
        # keep whichever the neighbouring edge is already on.
        labels.append(hit)
    lab = [None] * n
    for i in range(n):
        if len(labels[i]) == 1:
            lab[i] = labels[i][0]
    for _ in range(n):
        for i in range(n):
            if lab[i] is None:
                for j in (i - 1, (i + 1) % n):
                    if lab[j] is not None and lab[j] in labels[i]:
                        lab[i] = lab[j]
                        break
    for i in range(n):
        if lab[i] is None:
            lab[i] = labels[i][0]
    starts = [i for i in range(n) if lab[i] != lab[i - 1]]
    if not starts:
        pr = F.prims[lab[0]]
        if pr[0] != "C":
            raise SystemExit("closed ring on one line")
        _, cx, cy, r = pr
        return (f"M{cx - r:.2f},{cy:.2f} A{r:.2f},{r:.2f} 0 1 0 {cx + r:.2f},{cy:.2f} "
                f"A{r:.2f},{r:.2f} 0 1 0 {cx - r:.2f},{cy:.2f} Z")
    runs = []
    for si, s in enumerate(starts):
        e = starts[(si + 1) % len(starts)]
        idx = []
        i = s
        while True:
            idx.append(i)
            i = (i + 1) % n
            if i == e:
                break
        runs.append((lab[s], idx))
    def same(p, q):
        a, b = F.prims[p], F.prims[q]
        return p == q or (a[0] == b[0] == "L" and abs(a[1] * b[1] + a[2] * b[2]) > 1 - 1e-9
                          and abs(a[3] - b[3] * (a[1] * b[1] + a[2] * b[2])) < 0.01)

    def span(idx):
        return sum(math.hypot(pts[(i + 1) % n][0] - pts[i][0], pts[(i + 1) % n][1] - pts[i][1])
                   for i in idx)

    # Two shapes cut by lines a hair apart leave specks of edge between them:
    # drop those, and let the collinear runs on either side become one.
    changed = True
    while changed and len(runs) > 2:
        changed = False
        for k, (pid, idx) in enumerate(runs):
            if span(idx) < 0.05:
                del runs[k]
                changed = True
                break
            nk = (k + 1) % len(runs)
            if nk != k and same(pid, runs[nk][0]):
                runs[k] = (pid, idx + runs[nk][1])
                del runs[nk]
                changed = True
                break
    # The ring must still start on a run boundary.
    verts = []
    for k, (pid, idx) in enumerate(runs):
        prev = runs[k - 1][0]
        verts.append(_meet(F.prims[prev], F.prims[pid], pts[idx[0]]))
    out = [f"M{verts[0][0]:.2f},{verts[0][1]:.2f}"]
    for k, (pid, idx) in enumerate(runs):
        end = verts[(k + 1) % len(runs)]
        pr = F.prims[pid]
        if k == len(runs) - 1:
            if pr[0] == "L":
                out.append("Z")
                break
        if pr[0] == "L":
            out.append(f"L{end[0]:.2f},{end[1]:.2f}")
        else:
            _, cx, cy, r = pr
            tot = 0.0
            for i in idx:
                a, b = pts[i], pts[(i + 1) % n]
                tot += math.atan2((a[0] - cx) * (b[1] - cy) - (a[1] - cy) * (b[0] - cx),
                                  (a[0] - cx) * (b[0] - cx) + (a[1] - cy) * (b[1] - cy))
            out.append(f"A{r:.2f},{r:.2f} 0 {1 if abs(tot) > math.pi else 0} "
                       f"{1 if tot > 0 else 0} {end[0]:.2f},{end[1]:.2f}")
            if k == len(runs) - 1:
                out.append("Z")
    return " ".join(out)


def path_d(F, geom, min_area=0.05):
    polys = list(geom.geoms) if hasattr(geom, "geoms") else [geom]
    parts = []
    for p in polys:
        if not isinstance(p, Polygon) or p.is_empty or p.area < min_area:
            continue
        parts.append(_ring_d(F, p.exterior.coords))
        parts.extend(_ring_d(F, r.coords) for r in p.interiors)
    return " ".join(parts)


def parts(geom, min_area=0.05):
    polys = list(geom.geoms) if hasattr(geom, "geoms") else [geom]
    return [p for p in polys if isinstance(p, Polygon) and p.area > min_area]


def pick(geom, near):
    """The connected part of geom closest to a pixel point."""
    from shapely.geometry import Point
    return min(parts(geom), key=lambda p: p.distance(Point(near)))


def fitted(design, rot=0.0, flip=False, **kw):
    """Run a design twice: once to measure it, once placed in the 512 box."""
    F0 = Frame(scale=100.0, rot=rot, flip=flip)
    x0, y0, x1, y1 = unary_union([g for _, g in design(F0, **kw)]).bounds
    x0, y0, x1, y1 = (v / 100.0 for v in (x0, y0, x1, y1))
    sc = (SIZE - 2 * MARGIN) / max(x1 - x0, y1 - y0)
    F = Frame(scale=sc, ox=SIZE / 2 - sc * (x0 + x1) / 2, oy=SIZE / 2 - sc * (y0 + y1) / 2,
              rot=rot, flip=flip)
    return F, design(F, **kw)


def check(shapes):
    """Pieces must not overlap: a flat mark has to survive one-colour printing."""
    bad = []
    for i in range(len(shapes)):
        for j in range(i + 1, len(shapes)):
            a = shapes[i][1].intersection(shapes[j][1]).area
            if a > 0.01:
                bad.append((i, j, round(a, 2)))
    return bad


def write(path, F, shapes):
    merged = {}
    for col, g in shapes:
        merged.setdefault(col, []).append(g)
    body = []
    for col, gs in merged.items():
        d = " ".join(path_d(F, g) for g in gs)
        body.append(f'  <path fill="{col}" fill-rule="evenodd" d="{d}"/>')
    Path(path).write_text(
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {SIZE} {SIZE}" '
        f'width="{SIZE}" height="{SIZE}">\n' + "\n".join(body) + "\n</svg>\n")
    return sum(b.count("L") + b.count("A") + b.count("M") for b in body)
