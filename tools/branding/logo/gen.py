"""Draws the Nucleon mark and the concept marks it was chosen from: woven
valknuts and three interlocked Snoldelev horns, as exact lines and arcs.

  gen.py            write every mark to Gui/Resources/Branding/concepts
  gen.py <name>...  write only those

Needs shapely; brand.py, sheet.py and overlay.py also need cairosvg and Pillow.
"""
import math
import sys
from pathlib import Path

from shapely.geometry import Point
from shapely.ops import unary_union

import clean as C
from clean import GREY, ORANGE

OUT = Path(__file__).resolve().parents[3] / "Gui" / "Resources" / "Branding" / "concepts"
# The implied triangle of each horn mark written this run, in SVG pixels.
TRIANGLES = {}
BLUE = "#307dc3"
H = math.sqrt(3) / 2


def pol(r, deg, c=(0.0, 0.0)):
    a = math.radians(deg)
    return (c[0] + r * math.cos(a), c[1] + r * math.sin(a))


# ---------------------------------------------------------------- valknut

def valknut(F, bar="left", S=300.0, t=41.5, d=131.0, g=15.5, wb=23.5):
    def tri(x, y):
        return dict(TL=(x, y), TR=(x + S, y), AP=(x + S / 2, y + S * H),
                    iTL=(x + t * math.sqrt(3), y + t), iTR=(x + S - t * math.sqrt(3), y + t),
                    iAP=(x + S / 2, y + S * H - 2 * t))
    T3, T2, T1 = tri(0, 0), tri(d, 0), tri(d / 2, -d * H)

    def quad(a, b, bi, ai):
        return [F.P(*p) for p in (a, b, bi, ai)]

    q = dict(
        t3left=quad(T3["TL"], T3["AP"], T3["iAP"], T3["iTL"]),
        top=quad(T3["TL"], T2["TR"], T2["iTR"], T3["iTL"]),
        t2right=quad(T2["TR"], T2["AP"], T2["iAP"], T2["iTR"]),
        left=quad(T2["AP"], T1["TL"], T1["iTL"], T2["iAP"]),
        t1top=quad(T1["TL"], T1["TR"], T1["iTR"], T1["iTL"]),
        right=quad(T1["TR"], T3["AP"], T3["iAP"], T1["iTR"]),
    )
    b = {k: C.poly(F, v) for k, v in q.items()}
    G = F.D(g)
    big = {k: C.grow_convex(F, q[k], G) for k in ("top", "left", "right")}

    top = b["top"].difference(big["left"])
    right = b["right"].difference(big["top"])
    left = b["left"].difference(big["right"])
    top_l, top_r = C.pick(top, F.P(*T3["TL"])), C.pick(top, F.P(*T2["TR"]))
    right_u, right_d = C.pick(right, F.P(*T1["TR"])), C.pick(right, F.P(*T3["AP"]))
    left_u, left_d = C.pick(left, F.P(*T1["TL"])), C.pick(left, F.P(*T2["AP"]))

    y1 = T3["AP"][1]

    def lx(y):
        return T1["TL"][0] + (y - T1["TL"][1]) / math.sqrt(3)

    if bar is None:
        return [(GREY, unary_union([b["t1top"], left_u, right_u])),
                (GREY, unary_union([b["t2right"], top_r, left_d])),
                (ORANGE, unary_union([b["t3left"], right_d, top_l]))]
    if bar == "left":
        y0 = T1["TL"][1]
        off = -(27.6 + wb) / H
    else:
        y0 = T1["TL"][1] - 35.0
        off = 2 * t / H
    bq = [F.P(lx(y0) + off, y0), F.P(lx(y0) + off + wb / H, y0),
          F.P(lx(y1) + off + wb / H, y1), F.P(lx(y1) + off, y1)]
    blue = C.poly(F, bq).difference(big["top"])
    if bar == "right":
        # The bar surfaces beside the orange limb it ran under.
        rd = list(right_d.exterior.coords)[:-1]
        blue = blue.difference(C.grow_convex(F, rd, G))

    orange = unary_union([b["t3left"], right_d, top_l]).difference(blue)
    grey1 = unary_union([b["t1top"], left_u, right_u]).difference(blue)
    grey2 = unary_union([b["t2right"], top_r, left_d]).difference(blue)
    return [(GREY, grey1), (GREY, grey2), (ORANGE, orange), (BLUE, blue)]


# ------------------------------------------------------------------ horns

HORN = dict(r=1.0, e=-0.35, m=95.0, t=62.0, w0=0.5, tipw=0.09)
PHI0 = -55.68


def horn_model(k, r, e, m, t, w0, tipw):
    """Model-space (y up) construction of horn k: wedge centre and angles, and
    the outer and inner edge circles fitted through the tapered outline."""
    a = 90.0 + 120.0 * k
    c = pol(r + e, a + 90.0)
    th0, th1 = a + 270.0 - m, a + 270.0 + t

    def edge(side):
        return C.circle3(*[pol(r + side * (tipw + (w0 - tipw) * (1 - u)) / 2,
                               th0 + (th1 - th0) * u, c) for u in (0.0, 0.5, 1.0)])

    return c, th0, th1, edge(1), edge(-1)


def horn(F, k, grow=0.0, extend=0.0, far=False, run=0.0, **kw):
    hp = {**HORN, **{n: v for n, v in kw.items() if n in HORN}}
    c, th0, th1, (co, ro), (ci, ri) = horn_model(k, **hp)
    cp = F.P(*c)

    def ang(th):
        p = F.P(*pol(1.0, th, c))
        return math.atan2(p[1] - cp[1], p[0] - cp[0])

    body = C.disc(F, F.P(*co), F.D(ro) + grow).difference(C.disc(F, F.P(*ci), F.D(ri) - grow))
    a0 = ang(th0 - extend)
    turn = (ang(th0 - extend + 1.0) - a0 + math.pi) % (2 * math.pi) - math.pi
    # `run` carries the tip on round the same two circles.
    sweep = math.copysign(math.radians(th1 - th0 + extend + run), turn)
    if far:
        # The other part of the same two circles: a crescent that swings
        # round the outside of the mark instead of through its centre.
        sweep = -math.copysign(2 * math.pi - abs(sweep), sweep)
    return body.intersection(C.wedge(F, cp, a0, sweep, grow))


def inradius(phi, **kw):
    """Model-space inradius of the equilateral triangle, one side square to
    angle phi, that the three horn bellies touch."""
    hp = {**HORN, **{n: v for n, v in kw.items() if n in HORN}}
    n0 = pol(1.0, phi)
    rho = None
    for k in range(3):
        c, th0, th1, (co, ro), _ = horn_model(k, **hp)
        tp = (co[0] + ro * n0[0], co[1] + ro * n0[1])
        at = (math.degrees(math.atan2(tp[1] - c[1], tp[0] - c[0])) - th0) % 360.0
        # Only the horn whose belly faces this side counts, not the far side of a circle.
        if at <= th1 - th0:
            d = tp[0] * n0[0] + tp[1] * n0[1]
            rho = d if rho is None else max(rho, d)
    return rho


def corner_inset(phi, **kw):
    """How far to pull the sides in so each triangle vertex lies on a horn's
    outer edge: the mouth and the belly flat of one horn then meet in it."""
    hp = {**HORN, **{n: v for n, v in kw.items() if n in HORN}}
    rho = inradius(phi, **kw)
    found = []
    for k in range(3):
        _, _, _, (co, ro), _ = horn_model(k, **hp)
        for j in range(3):
            u = pol(1.0, phi + 60.0 + 120.0 * j)
            b = u[0] * co[0] + u[1] * co[1]
            disc = b * b - (co[0] ** 2 + co[1] ** 2 - ro * ro)
            if disc < 0:
                continue
            for s in (b + math.sqrt(disc), b - math.sqrt(disc)):
                inset = rho - s / 2
                if 1e-4 < inset < 0.5 * rho:
                    found.append(inset)
    return min(found)


def triangle(F, phi, grow=0.0, inset=0.0, **kw):
    # A hair outside the bellies, so a side never grazes an arc; `inset` pulls
    # the sides in, grinding a flat onto each belly.
    rho = inradius(phi, **kw) + 1e-6 + grow / F.s - inset
    return rho, C.poly(F, [F.P(*pol(2 * rho, phi + 60.0 + 120.0 * j)) for j in range(3)])


def square_cut(F, tail, phi, trim, **kw):
    """Half-plane that ends a tail on a line parallel to the triangle side the
    tail points away from, `trim` of the way back from its tip."""
    pts = list(triangle(F, phi, **kw)[1].exterior.coords)[:-1]
    ctr = (sum(p[0] for p in pts) / 3, sum(p[1] for p in pts) / 3)
    best = None
    for a, b in zip(pts, pts[1:] + pts[:1]):
        L = math.hypot(b[0] - a[0], b[1] - a[1])
        d = ((b[0] - a[0]) / L, (b[1] - a[1]) / L)
        n = (d[1], -d[0])
        if (a[0] - ctr[0]) * n[0] + (a[1] - ctr[1]) * n[1] < 0:
            n = (-n[0], -n[1])
        c = tail.centroid
        s = (c.x - ctr[0]) * n[0] + (c.y - ctr[1]) * n[1]
        if best is None or s < best[0]:
            best = (s, d, n)
    _, d, n = best
    vs = [(x - ctr[0]) * n[0] + (y - ctr[1]) * n[1] for x, y in tail.exterior.coords]
    v = min(vs) + trim * (max(vs) - min(vs))
    o = (ctr[0] + n[0] * v, ctr[1] + n[1] * v)
    far = C.FAR
    return C.poly(F, [(o[0] - d[0] * far, o[1] - d[1] * far), (o[0] + d[0] * far, o[1] + d[1] * far),
                      (o[0] + d[0] * far + n[0] * far, o[1] + d[1] * far + n[1] * far),
                      (o[0] - d[0] * far + n[0] * far, o[1] - d[1] * far + n[1] * far)])


def corner_patch(F, k, grow=0.0, bell=0.0, **kw):
    """The sliver that carries horn k's fat end out to a point of the kissing
    triangle: from the point where the outer curve touches one side, straight
    along that side to the vertex, and back along the side the mouth lies on."""
    hp = {**HORN, **{n: v for n, v in kw.items() if n in HORN}}
    cs = [horn_model(j, **hp)[3] for j in range(3)]
    (co, ro), d = cs[k], math.hypot(*cs[k][0])
    rho = ro - d / 2
    unit = [(c[0] / d, c[1] / d) for c, _ in cs]
    nb, na, nv = unit[(k + 1) % 3], unit[k], unit[(k + 2) % 3]
    V = (-2 * rho * nv[0], -2 * rho * nv[1])
    T = (co[0] + ro * nb[0], co[1] + ro * nb[1])
    foot = (co[0] + (rho - d) * na[0], co[1] + (rho - d) * na[1])
    half = math.sqrt(ro * ro - (rho - d) ** 2)
    ta = (-na[1], na[0])
    M = min(((foot[0] + s * half * ta[0], foot[1] + s * half * ta[1]) for s in (1, -1)),
            key=lambda p: math.hypot(p[0] - V[0], p[1] - V[1]))
    if not bell:
        pts = [F.P(*p) for p in (V, T, M)]
        return C.grow_convex(F, pts, grow) if grow else C.poly(F, pts)
    # Trumpet bell: leave the outer curve `bell` degrees before it would touch
    # the side, on a shallow reverse curve that reaches the side at the vertex.
    at = math.atan2(T[1] - co[1], T[0] - co[0])
    am = math.atan2(M[1] - co[1], M[0] - co[0])
    turn = math.copysign(math.radians(bell), (am - at + math.pi) % (2 * math.pi) - math.pi)
    u = (math.cos(at + turn), math.sin(at + turn))
    J = (co[0] + ro * u[0], co[1] + ro * u[1])
    vj = (V[0] - J[0], V[1] - J[1])
    rf = (vj[0] ** 2 + vj[1] ** 2) / (2 * (vj[0] * u[0] + vj[1] * u[1]))
    fc = (J[0] + rf * u[0], J[1] + rf * u[1])
    pts = [F.P(*p) for p in (V, J, M)]
    tri = C.grow_convex(F, pts, grow) if grow else C.poly(F, pts)
    return tri.difference(C.disc(F, F.P(*fc), F.D(rf) - grow))


def horn_pieces(F, gap=0.06, phi=None, extend=40.0, clip=True, far=False, tails=True,
                tail_trim=None, run=0.0, hold=0.0, point=False, bell=0.0, planes=None, **kw):
    """Six visible pieces, mouth to tip: each horn runs over the one before
    and under the next one round. Each carries its outline grown by the gap.
    With phi set, the mouths run on and are cut flush by the bounding triangle."""
    G = F.D(gap)
    ext = extend if phi is not None or planes else 0.0
    hs = [horn(F, k, extend=ext, far=far, run=run, **kw) for k in range(3)]
    big = [horn(F, k, grow=G, extend=ext, far=far, run=run, **kw) for k in range(3)]
    # A tip that reaches a mouth must not cut it: only the horn up to its
    # drawn length, less `hold` degrees, goes over the one before.
    cut = ([horn(F, k, grow=G, extend=ext, far=far, run=run - hold, **kw) for k in range(3)]
           if run or hold else big)
    if planes:
        # Each mouth is cut by one side of the triangle only; the rest of the
        # horn is free to swell past the other sides.
        rho, normals = planes
        for k, n in enumerate(normals):
            def half(grow):
                d, tn, far = rho + grow / F.s, (-n[1], n[0]), 50.0
                q = [(d * n[0] + s * far * tn[0] - b * far * n[0],
                      d * n[1] + s * far * tn[1] - b * far * n[1])
                     for s, b in ((1, 0), (-1, 0), (-1, 1), (1, 1))]
                return C.poly(F, [F.P(*p) for p in q])
            hs[k] = hs[k].intersection(half(0.0))
            big[k] = big[k].intersection(half(G))
            if cut is not big:
                cut[k] = cut[k].intersection(half(G))
    if point:
        hs = [h.union(corner_patch(F, k, bell=bell, **kw)) for k, h in enumerate(hs)]
        big = [h.union(corner_patch(F, k, grow=G, bell=bell, **kw)) for k, h in enumerate(big)]
        cut = [h.union(corner_patch(F, k, grow=G, bell=bell, **kw)) for k, h in enumerate(cut)]
    if phi is not None and clip:
        _, tri = triangle(F, phi, **kw)
        _, tri_big = triangle(F, phi, grow=G, **kw)
        hs = [h.intersection(tri) for h in hs]
        big = [h.intersection(tri_big) for h in big]
        cut = [h.intersection(tri_big) for h in cut]
    out = []
    for k in range(3):
        vis = hs[k].difference(cut[(k + 1) % 3])
        halo = big[k].difference(hs[(k + 1) % 3])
        ps = sorted(C.parts(vis), key=lambda p: -p.area)
        if not tails:
            ps = ps[:1]
        elif len(ps) > 1:
            # A tail that runs on to the triangle stops short of the mouth it meets there.
            tail = ps[1].difference(big[(k + 2) % 3])
            if tail_trim is not None:
                tail = tail.intersection(square_cut(F, tail, phi, tail_trim, **kw))
            ts = sorted(C.parts(tail), key=lambda p: p.distance(ps[0]))
            ps = ps[:1] + ts[:1]
        for name, p in zip(("body", "tip"), ps):
            grown = max(C.parts(halo), key=lambda h: h.intersection(p).area)
            out.append(dict(k=k, kind=name, colour=ORANGE if k == 0 else GREY,
                            geom=p, grown=grown))
    return out


def shapes_of(pieces, extra=()):
    return [(p["colour"], p["geom"]) for p in pieces] + list(extra)


def lace(F, pieces, accent, param, window, first_over=True, flip_at=(), rule=None,
         show=False):
    """Thread an accent through the pieces, alternating over and under in the
    order `param` gives, or as `rule(piece, n)` says. Under: the accent is cut
    by the piece's grown outline. Over: the piece is cut by the accent."""
    hits = []
    for i, p in enumerate(pieces):
        for comp in C.parts(p["geom"].intersection(accent), 1e-9):
            lo, hi = param(comp)
            hits.append((lo, hi, i))
    hits.sort()
    over = first_over
    for n, (lo, hi, i) in enumerate(hits):
        if n in flip_at:
            over = not over
        if rule:
            over = rule(pieces[i], n)
        if show:
            print("  hit", n, round(lo, 2), round(hi, 2), pieces[i]["k"], pieces[i]["kind"],
                  "over" if over else "under")
        win = window(lo, hi)
        if rule and not over:
            # One rule for every crossing needs no window: cut by the whole outline.
            accent = accent.difference(pieces[i]["grown"])
            continue
        if over:
            pieces[i]["geom"] = pieces[i]["geom"].difference(accent.intersection(win))
        else:
            accent = accent.difference(pieces[i]["grown"].intersection(win))
        over = not over
    return accent, hits


def centre_and_bounds(F, pieces):
    u = unary_union([p["geom"] for p in pieces])
    return F.P(0.0, 0.0), u.bounds, u


def snoldelev_plain(F, **kw):
    return shapes_of(horn_pieces(F, **kw))


def snoldelev_bar(F, offset=0.0, width=0.11, angle=60.0, first_over=True, flip_at=(),
                  top=None, bottom=None, **kw):
    """A straight bar laced through the horns. `angle` is its axis on the page
    (60 and 120 run parallel to the triangle's sides, 90 is its altitude);
    `top` and `bottom` move the flat ends off the mark's own top and foot,
    and top="apex" reaches the bounding triangle's apex."""
    pieces = horn_pieces(F, **kw)
    o, (x0, y0, x1, y1), u = centre_and_bounds(F, pieces)
    d = (math.cos(math.radians(angle)), math.sin(math.radians(angle)))
    n = (-d[1], d[0])
    w = F.D(width)
    p = (o[0] + n[0] * F.D(offset), o[1] + n[1] * F.D(offset))
    if top == "apex":
        ya = min(y for _, y in triangle(F, **kw)[1].exterior.coords)
    else:
        ya = y0 + F.D(top or 0.0)
    yb = y1 + F.D(bottom or 0.0)
    bar = C.slab(F, p, d, -w / 2, w / 2).intersection(
        C.slab(F, (0.0, ya), (1.0, 0.0), 0.0, yb - ya))

    def param(g):
        ts = [(x - p[0]) * d[0] + (y - p[1]) * d[1] for x, y in g.exterior.coords]
        return min(ts), max(ts)

    def window(lo, hi):
        m = F.D(0.2)
        q = (p[0] + d[0] * (lo - m), p[1] + d[1] * (lo - m))
        return C.slab(F, q, (-n[0], -n[1]), 0.0, hi - lo + 2 * m)

    bar, hits = lace(F, pieces, bar, param, window, first_over, flip_at)
    return shapes_of(pieces, [(BLUE, bar)])


def snoldelev_ring(F, radius=0.9, width=0.09, first_over=True, flip_at=(), rule=None,
                   show=False, **kw):
    """A ring on the mark's centre, laced through the horns. radius="in" is
    the bounding triangle's inscribed circle."""
    pieces = horn_pieces(F, **kw)
    o = F.P(0.0, 0.0)
    if radius == "in":
        radius = triangle(F, **kw)[0] - width / 2
    ring = C.disc(F, o, F.D(radius + width / 2)).difference(C.disc(F, o, F.D(radius - width / 2)))

    def param(g):
        c = g.centroid
        a0 = math.atan2(c.y - o[1], c.x - o[0])
        ds = [((math.atan2(y - o[1], x - o[0]) - a0 + math.pi) % (2 * math.pi)) - math.pi
              for x, y in g.exterior.coords]
        return a0 + min(ds), a0 + max(ds)

    def window(lo, hi):
        m = math.radians(7.0)
        return C.wedge(F, o, lo - m, hi - lo + 2 * m)

    ring, hits = lace(F, pieces, ring, param, window, first_over, flip_at, rule, show)
    return shapes_of(pieces, [(BLUE, ring)])


def snoldelev_dot(F, radius=None, **kw):
    """A dot in the eye of the knot."""
    pieces = horn_pieces(F, **kw)
    o, _, u = centre_and_bounds(F, pieces)
    r = radius and F.D(radius) or u.distance(Point(o)) - F.D(kw.get("gap", 0.06))
    return shapes_of(pieces, [(BLUE, C.disc(F, o, r))])


def snoldelev_rims(F, depth=0.13, only=(0, 1, 2), **kw):
    """A band across each horn's mouth, like the metal rim of a drinking horn."""
    pieces = horn_pieces(F, **kw)
    phi = kw["phi"]
    g = F.D(kw.get("gap", 0.06))
    rho, _ = triangle(F, **kw)
    o = F.P(0.0, 0.0)
    extra = []
    for p in pieces:
        if p["kind"] != "body" or p["k"] not in only:
            continue
        best = None
        for j in range(3):
            q = F.P(*pol(rho, phi + 120.0 * j))
            h = math.dist(q, o)
            inward = ((o[0] - q[0]) / h, (o[1] - q[1]) / h)
            along = (inward[1], -inward[0])
            # The mouth is the side this horn has a flat edge on; its belly only grazes one.
            flat = p["geom"].boundary.intersection(C.slab(F, q, along, -0.01, 0.01)).length
            if best is None or flat > best[0]:
                best = (flat, p["geom"].intersection(C.slab(F, q, along, 0.0, F.D(depth))),
                        C.slab(F, q, along, F.D(depth) + g, C.FAR))
        extra.append((BLUE, best[1]))
        p["geom"] = p["geom"].intersection(best[2])
    return shapes_of(pieces, extra)


def snoldelev_tips(F, **kw):
    """The three tips that surface past each crossing, in blue."""
    pieces = horn_pieces(F, **kw)
    for p in pieces:
        if p["kind"] == "tip":
            p["colour"] = BLUE
    return shapes_of(pieces)


def snoldelev_ground(F, thick=0.09, span="triangle", **kw):
    """A ground line under the mark, as long as the bounding triangle's base
    or as the mark itself."""
    pieces = horn_pieces(F, **kw)
    _, (x0, y0, x1, y1), _ = centre_and_bounds(F, pieces)
    g = F.D(kw.get("gap", 0.06))
    if span == "triangle":
        xs = [x for x, _ in triangle(F, **kw)[1].exterior.coords]
        x0, x1 = min(xs), max(xs)
    t = F.D(thick)
    bar = C.poly(F, [(x0, y1 + g), (x1, y1 + g), (x1, y1 + g + t), (x0, y1 + g + t)])
    return shapes_of(pieces, [(BLUE, bar)])


def emit(name, design, **kw):
    F, shapes = C.fitted(design, **kw)
    bad = C.check(shapes)
    n = C.write(OUT / f"{name}.svg", F, shapes)
    print(name, "nodes", n, "overlaps", bad)
    return F


def note_triangle(name, F, phi, rho):
    TRIANGLES[name] = [F.P(*pol(2 * rho, phi + 60.0 + 120.0 * j)) for j in range(3)]


def emit_h(name, design, turn=0.0, corner=False, **kw):
    """Horn marks: stand the bounding triangle on a flat side."""
    phi = PHI0 + turn
    if corner:
        kw["inset"] = corner_inset(phi, **kw)
    F = emit(name, design, flip=True, rot=90.0 + phi, phi=phi, **kw)
    note_triangle(name, F, phi, inradius(phi, **kw) - kw.get("inset", 0.0))


def kissing(past=None, square=True, **kw):
    """The triangle the horns imply without being cut by it: its sides are the
    common tangents of the three equal outer-edge circles. Each side touches
    two horns at points mirrored about its middle, one near a mouth and one
    near a tail. Returns (phi, inradius, horn parameters). With `square` the
    mouth angle is set so each mouth is cut parallel to the side it faces;
    with `past` the tip angle carries each tail that many degrees beyond the
    point where it touches its side."""
    hp = {**HORN, **{n: v for n, v in kw.items() if n in HORN}}
    for _ in range(20):
        c, th0, th1, (co, ro), _ = horn_model(0, **hp)
        d = math.hypot(*co)
        co1 = horn_model(1, **hp)[3][0]
        phi = math.degrees(math.atan2(co1[1], co1[0]))
        if square:
            # Horn 0's mouth is a radial cut at -m degrees; the sides run at phi + 90 + 120j.
            hp["m"] = min(((-(phi + 90.0 + 120.0 * j)) % 180.0 for j in range(3)),
                          key=lambda v: abs(v - hp["m"]))
        if past is not None:
            n = horn_model(2, **hp)[3][0]
            p = (co[0] + ro * n[0] / d, co[1] + ro * n[1] / d)
            touch = (math.degrees(math.atan2(p[1] - c[1], p[0] - c[0])) - th0) % 360.0
            hp["t"] = touch - hp["m"] + past
    return phi, ro - d / 2, hp


def vertexed(past=0.0, **kw):
    """The triangle whose points are the outer corners of the three mouths and
    whose sides the tails touch; the bellies swell past it. Returns the angle
    of one side's normal, the inradius, the horn parameters and, for each
    horn, the outward normal of the side its mouth is cut on."""
    hp = {**HORN, **{n: v for n, v in kw.items() if n in HORN}}
    for _ in range(20):
        c, th0, th1, (co, ro), _ = horn_model(0, **hp)
        d, a0 = math.hypot(*co), math.degrees(math.atan2(co[1], co[0]))
        rho = (ro + math.sqrt(3 * ro * ro - 2 * d * d)) / 4
        off = math.degrees(math.acos((rho - ro) / d))

        def pos(p):
            return (math.degrees(math.atan2(p[1] - c[1], p[0] - c[0])) - th0 + 180) % 360 - 180

        best = None
        for s in (1, -1):
            n = pol(1.0, a0 + s * off)
            V = (-2 * rho * n[0], -2 * rho * n[1])
            if best is None or abs(pos(V)) < abs(pos(best[1])):
                best = (a0 + s * off, V, n)
        na, V, n = best
        touch = pos((co[0] + ro * n[0], co[1] + ro * n[1])) % 360.0
        hp["t"] = touch - hp["m"] + past
    # Of the two sides through the vertex, the mouth lies on the one the outer
    # curve stays inside of just after leaving the vertex.
    beta = math.degrees(math.atan2(V[1] - co[1], V[0] - co[0]))
    P = pol(ro, beta + 10.0, co)
    mouth = min((pol(1.0, na + s * 120.0) for s in (1, -1)), key=lambda m: P[0] * m[0] + P[1] * m[1])
    ma = math.degrees(math.atan2(mouth[1], mouth[0]))
    return na, rho, hp, [pol(1.0, ma + 120.0 * k) for k in range(3)]


def emit_v(name, design, past=0.0, **kw):
    """Horn marks with their mouth corners on the points of the triangle and
    the outer curves left whole, swelling past its sides."""
    phi, rho, hp, normals = vertexed(past, **kw)
    kw = dict(flip=True, planes=(rho, normals), **{**kw, **hp})

    def orange_x(turn):
        _, shapes = C.fitted(design, rot=90.0 + phi + turn, **kw)
        return unary_union([s for col, s in shapes if col == ORANGE]).centroid.x

    # Of the three ways to stand it on a side, keep the orange horn bottom left.
    turn = min((0.0, 120.0, 240.0), key=orange_x)
    note_triangle(name, emit(name, design, rot=90.0 + phi + turn, **kw), phi, rho)


def emit_k(name, design, past=None, flush=False, **kw):
    """Horn marks standing in their implied triangle. Nothing is clipped,
    unless `flush` runs each mouth on until its flat lies on the side it faces."""
    phi, rho, hp = kissing(past, **kw)
    if flush:
        assert abs(inradius(phi, **{**kw, **hp}) - rho) < 1e-9
        kw["phi"] = phi
    note_triangle(name, emit(name, design, flip=True, rot=90.0 + phi, **{**kw, **hp}), phi, rho)


FAR = dict(far=True, clip=False)
UNDER = lambda piece, n: False  # noqa: E731

TABLE = {
    "valknut-b19-bar-left": (lambda n: emit(n, valknut, bar="left"),
                             "Unicursal valknut with a woven blue bar on the left"),
    "valknut-b19-bar-right": (lambda n: emit(n, valknut, bar="right"),
                              "Unicursal valknut with a woven blue bar on the right"),
    "valknut-b19-plain": (lambda n: emit(n, valknut, bar=None),
                          "Clean valknut without the blue bar"),
    "snoldelev-b19-tri": (lambda n: emit_h(n, snoldelev_plain),
                          "Base: mouths cut flush on the bounding triangle, flat side down"),
    "snoldelev-b19-tri-corners": (lambda n: emit_h(n, snoldelev_plain, corner=True, tails=False),
                                  "Corners: each horn fills one corner of the triangle, no tails"),
    "snoldelev-b19-tri-corners-tails": (lambda n: emit_h(n, snoldelev_plain, corner=True,
                                                         tipw=0.16, run=60.0, hold=60.0),
                                        "Corners with tails: each tail lies flat on a side "
                                        "and stops at the next mouth"),
    "snoldelev-b19-tri-corners-slim": (lambda n: emit_h(n, snoldelev_plain, corner=True,
                                                        w0=0.38, tails=False),
                                       "Corners, slimmer horns, no tails"),
    "snoldelev-b19-tri-corners-slim-tails": (lambda n: emit_h(n, snoldelev_plain, corner=True,
                                                              w0=0.38, tipw=0.2, run=60.0, hold=60.0),
                                             "Corners, slimmer horns, tails flat on the sides"),
    "snoldelev-b19-kiss": (lambda n: emit_k(n, snoldelev_plain, past=0.0),
                           "Kiss: nothing cut; horns touch the implied triangle, tails end on it"),
    "snoldelev-b19-kiss-point": (lambda n: emit_k(n, snoldelev_plain, past=20.0, tipw=0.015),
                                 "Kiss, pointed tails that touch the triangle and curl away"),
    "snoldelev-b19-kiss-slim": (lambda n: emit_k(n, snoldelev_plain, past=0.0, w0=0.4, tipw=0.08),
                                "Kiss, slimmer horns"),
    "snoldelev-b19-kiss-flush": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                  hold=30.0),
                                 "Mouth flats on the triangle, outer curves tangent to the next side"),
    "snoldelev-b19-kiss-flush-open": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                       hold=30.0, e=-0.45),
                                      "As kiss-flush, horns swung wider for a more open centre"),
    "snoldelev-b19-kiss-flush-slim": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                       hold=30.0, w0=0.4, tipw=0.08),
                                      "As kiss-flush, slimmer horns"),
    "snoldelev-b19-kiss-apex": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                 hold=30.0, point=True),
                                "Fat ends carried out to the points of the triangle"),
    "snoldelev-b19-kiss-apex-small": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                       point=True, tails=False, gap=0.12),
                                      "Kiss-apex for 16 to 32 px: no tails, wider gaps"),
    "snoldelev-b19-kiss-apex-open": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                      hold=30.0, point=True, e=-0.45),
                                     "As kiss-apex, horns swung wider for a more open centre"),
    "snoldelev-b19-kiss-apex-slim": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                      hold=30.0, point=True, w0=0.4, tipw=0.08),
                                     "As kiss-apex, slimmer horns"),
    "snoldelev-b19-kiss-swell": (lambda n: emit_v(n, snoldelev_plain, hold=30.0, e=-0.25),
                                 "Mouth corners on the points; the outer curves swell past the sides"),
    "snoldelev-b19-kiss-swell-soft": (lambda n: emit_v(n, snoldelev_plain, hold=30.0, e=-0.15),
                                      "As kiss-swell, horns drawn in so the swell is smaller"),
    "snoldelev-b19-kiss-bell": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                 hold=30.0, point=True, bell=10.0),
                                "Kiss-apex with a subtle trumpet-bell flare out to each point"),
    "snoldelev-b19-kiss-bell-deep": (lambda n: emit_k(n, snoldelev_plain, past=0.0, flush=True,
                                                      hold=30.0, point=True, bell=18.0),
                                     "As kiss-bell, deeper flare"),
    "snoldelev-b19-tri-plumb": (lambda n: emit_h(n, snoldelev_bar, angle=90.0, top="apex"),
                                "Plumb: the triangle's altitude, apex to ground, laced through"),
    "snoldelev-b19-tri-slant": (lambda n: emit_h(n, snoldelev_bar, angle=60.0, offset=0.35),
                                "Slant: bar parallel to the right side, breaking out top left"),
    "snoldelev-b19-tri-dot": (lambda n: emit_h(n, snoldelev_dot),
                              "Dot: a blue eye in the knot"),
    "snoldelev-b19-tri-rims": (lambda n: emit_h(n, snoldelev_rims),
                               "Rims: a band on each mouth, lying on the triangle's sides"),
    "snoldelev-b19-tri-tips": (lambda n: emit_h(n, snoldelev_tips),
                               "Tips: the three surfacing tips in blue"),
    "snoldelev-b19-tri-orbit": (lambda n: emit_h(n, snoldelev_ring, radius=1.05, rule=UNDER),
                                "Orbit: a ring behind the horns, breaking the triangle on all sides"),
    "snoldelev-b19-tri-ground": (lambda n: emit_h(n, snoldelev_ground, span="mark"),
                                 "Ground: a line under the foot"),
    "snoldelev-b19-circle": (lambda n: emit_h(n, snoldelev_plain, **FAR),
                             "Circle base: the horns swing round the outside instead of interlocking"),
    "snoldelev-b19-circle-dot": (lambda n: emit_h(n, snoldelev_dot, radius=0.36, **FAR),
                                 "Circle with a nucleus dot"),
    "snoldelev-b19-circle-ring": (lambda n: emit_h(n, snoldelev_ring, radius=0.55, width=0.11, **FAR),
                                  "Circle with an inner ring"),
    "snoldelev-b19-circle-orbit": (lambda n: emit_h(n, snoldelev_ring, radius=1.0, rule=UNDER, **FAR),
                                   "Circle with a ring passing behind the horns"),
    "snoldelev-b19-circle-bar": (lambda n: emit_h(n, snoldelev_bar, angle=60.0, top=-0.15, **FAR),
                                 "Circle with a slanted bar laced through"),
}

if __name__ == "__main__":
    for name in sys.argv[1:] or TABLE:
        TABLE[name][0](name)
