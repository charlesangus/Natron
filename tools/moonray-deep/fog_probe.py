"""Writes the fog probe scene and checks the deep images fog-probe.sh renders from it.

  fog_probe.py scene out.usda
  fog_probe.py check out_dir natron_tolerance tight_tolerance moonray_tolerance [--count-tolerance f]

The camera looks down -z from z = 8 with a square 2 * 0.29936 field, so a point at depth d and
ndc (x, y) sits at world (x, y) * d * 0.29936. Everything is symmetric in y, so the row order of an
image does not matter to the regions below.
"""

import math
import os
import sys

TAN_HALF = 20.955 / 2.0 / 35.0
CAMERA_Z = 8.0

FRONT_DEPTH = 7.0
BACK_DEPTH = 7.25
FRONT_X = (-1.2, 0.0)
BACK_X = (-0.4, 0.2)
CARD_Y = 0.8
PRESENCE = 0.5

FOG_HALF_X = 2.5
FOG_HALF_Y = 0.6
FOG_Z = (-2.0, 0.0)
FOG_ATTENUATION = 0.7

# The fog is full thickness for |ndc y| < 0.2; the pixel filter reaches about 2 pixels past an edge.
MARGIN = 0.06
FOG_BAND_Y = 0.15
REGIONS = {
    "front card + fog": ((-0.8, -0.4), (0.0, FOG_BAND_Y)),
    "both cards + fog": ((-0.4, 0.0), (0.0, FOG_BAND_Y)),
    "back card + fog": ((0.0, 0.2), (0.0, FOG_BAND_Y)),
    "fog only": ((0.2, 0.8), (0.0, FOG_BAND_Y)),
    "both cards, no fog": ((-0.4, 0.0), (0.35, 0.75)),
}
CARD_LAYERS = {
    "front card + fog": 1,
    "both cards + fog": 2,
    "back card + fog": 1,
    "fog only": 0,
    "both cards, no fog": 2,
}
BEHIND_CARDS = ("front card + fog", "both cards + fog", "back card + fog")
CARD_MAX_DEPTH = 0.5 * (BACK_DEPTH + CAMERA_Z - FOG_Z[1])
SEGMENT_EPS = 1e-4


def world(ndc, depth):
    return ndc * depth * TAN_HALF


def scene(path):
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade

    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")

    def material(name, colour, presence, volume):
        mat = UsdShade.Material.Define(stage, "/World/mtl/" + name)
        # A surface material on the fog box, even at presence 0, makes MoonRay leave the fog out of
        # the flat alpha (and out of the flat image entirely without deep output), so the box only
        # gets a volume shader.
        if not volume:
            dwa = UsdShade.Shader.Define(stage, mat.GetPath().AppendChild("dwa"))
            dwa.CreateIdAttr("DwaBaseMaterial")
            dwa.CreateInput("albedo", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*colour))
            dwa.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.6)
            dwa.CreateInput("presence", Sdf.ValueTypeNames.Float).Set(presence)
            dwa.CreateOutput("surface", Sdf.ValueTypeNames.Token)
            mat.CreateSurfaceOutput("moonray").ConnectToSource(dwa.ConnectableAPI(), "surface")
        else:
            vol = UsdShade.Shader.Define(stage, mat.GetPath().AppendChild("volume"))
            vol.CreateIdAttr("BaseVolume")
            vol.CreateInput("diffuse_color", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(0.8, 0.8, 0.8))
            vol.CreateInput("attenuation_color", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(1.0, 1.0, 1.0))
            vol.CreateInput("attenuation_intensity", Sdf.ValueTypeNames.Float).Set(FOG_ATTENUATION)
            vol.CreateOutput("volume", Sdf.ValueTypeNames.Token)
            mat.CreateVolumeOutput("moonray").ConnectToSource(vol.ConnectableAPI(), "volume")
        return mat

    def mesh(name, points, faces, mat, double_sided):
        m = UsdGeom.Mesh.Define(stage, "/World/" + name)
        m.CreatePointsAttr([Gf.Vec3f(*p) for p in points])
        m.CreateFaceVertexCountsAttr([len(f) for f in faces])
        m.CreateFaceVertexIndicesAttr([i for f in faces for i in f])
        m.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
        m.CreateDoubleSidedAttr(double_sided)
        UsdShade.MaterialBindingAPI.Apply(m.GetPrim()).Bind(mat)

    def card(name, xs, depth, colour):
        z = CAMERA_Z - depth
        x0, x1 = world(xs[0], depth), world(xs[1], depth)
        y = world(CARD_Y, depth)
        mesh(name, [(x0, -y, z), (x1, -y, z), (x1, y, z), (x0, y, z)], [[0, 1, 2, 3]],
             material(name, colour, PRESENCE, False), True)

    card("cardFront", FRONT_X, FRONT_DEPTH, (0.9, 0.15, 0.1))
    card("cardBack", BACK_X, BACK_DEPTH, (0.1, 0.3, 0.9))

    # A volume needs a closed mesh whose faces wind outwards.
    corners = [((-1, 1)[i & 1] * FOG_HALF_X, (-1, 1)[(i >> 1) & 1] * FOG_HALF_Y, FOG_Z[(i >> 2) & 1])
               for i in range(8)]
    faces = []
    for axis in range(3):
        for side in (0, 1):
            quad = [i for i in range(8) if ((i >> axis) & 1) == side]
            quad[2], quad[3] = quad[3], quad[2]
            a, b, c = (Gf.Vec3f(*corners[k]) for k in quad[:3])
            normal = Gf.Cross(b - a, c - a)
            if (normal[axis] > 0) != (side == 1):
                quad.reverse()
            faces.append(quad)
    mesh("fogBox", corners, faces, material("fog", (0.8, 0.8, 0.8), 0.0, True), False)

    sun = UsdLux.DistantLight.Define(stage, "/World/sun")
    sun.CreateIntensityAttr(3.0)
    # Unnormalised, a distant light's intensity is radiance over its half-degree disc, which leaves
    # the scene black and the flatten check comparing alpha only.
    sun.CreateNormalizeAttr(True)
    UsdGeom.XformCommonAPI(sun.GetPrim()).SetRotate(Gf.Vec3f(-35, 25, 0))
    cam = UsdGeom.Camera.Define(stage, "/World/cam")
    cam.CreateFocalLengthAttr(35.0)
    cam.CreateHorizontalApertureAttr(20.955)
    cam.CreateVerticalApertureAttr(20.955)
    cam.CreateClippingRangeAttr(Gf.Vec2f(0.1, 100.0))
    UsdGeom.XformCommonAPI(cam.GetPrim()).SetTranslate(Gf.Vec3d(0, 0, CAMERA_Z))
    stage.SetDefaultPrim(stage.GetPrimAtPath("/World"))
    stage.GetRootLayer().Save()
    return 0


class Deep:
    def __init__(self, path):
        import OpenImageIO as oiio

        self.path = path
        inp = oiio.ImageInput.open(path)
        if not inp:
            raise IOError(f"cannot open {path}")
        spec = inp.spec()
        dd = inp.read_native_deep_image()
        inp.close()
        if dd is None:
            raise IOError(f"{path} is not deep")
        self.w, self.h = spec.width, spec.height
        names = [dd.channelname(c) for c in range(dd.channels)]
        for need in ("R", "G", "B", "A", "Z", "ZBack"):
            if need not in names:
                raise IOError(f"{path} has no {need} channel: {names}")
        ch = {n: names.index(n) for n in ("R", "G", "B", "A", "Z", "ZBack")}
        self.pixels = []
        for p in range(self.w * self.h):
            self.pixels.append([tuple(dd.deep_value(p, ch[n], s) for n in ("R", "G", "B", "A", "Z", "ZBack"))
                                for s in range(dd.samples(p))])

    def total(self):
        return sum(len(s) for s in self.pixels)

    def volume(self, p):
        return [s for s in self.pixels[p] if s[5] > s[4] + SEGMENT_EPS]

    def card_layers(self, p):
        return [s for s in self.pixels[p] if s[5] <= s[4] + SEGMENT_EPS and s[4] < CARD_MAX_DEPTH]

    def flatten(self):
        out = []
        for samples in self.pixels:
            acc = [0.0, 0.0, 0.0, 0.0]
            for s in sorted(samples, key=lambda s: s[4]):
                t = 1.0 - acc[3]
                for k in range(4):
                    acc[k] += t * s[k]
            out.append(acc)
        return out

    def region(self, name):
        (x0, x1), (y0, y1) = REGIONS[name]
        picked = []
        for p in range(self.w * self.h):
            y, x = divmod(p, self.w)
            nx = (x + 0.5) / self.w * 2.0 - 1.0
            ny = abs(1.0 - (y + 0.5) / self.h * 2.0)
            if x0 + MARGIN <= nx <= x1 - MARGIN and y0 + (MARGIN if y0 > 0 else 0) <= ny <= y1 - MARGIN:
                picked.append(p)
        return picked


def read_flat(path):
    import OpenImageIO as oiio

    if not os.path.exists(path):
        return None
    buf = oiio.ImageBuf(path)
    pixels = buf.get_pixels(oiio.FLOAT)
    if pixels is None or buf.spec().nchannels < 4:
        return None
    return buf.spec().width, buf.spec().height, pixels


def flatten_rmse(deep, flat_path):
    flat = read_flat(flat_path)
    if flat is None:
        return None
    w, h, pixels = flat
    if (w, h) != (deep.w, deep.h):
        return None
    rgba = deep.flatten()
    best = None
    for flip in (False, True):
        s = 0.0
        for p in range(w * h):
            y, x = divmod(p, w)
            ref = pixels[h - 1 - y if flip else y][x]
            s += sum((rgba[p][c] - float(ref[c])) ** 2 for c in range(4))
        r = math.sqrt(s / (w * h * 4))
        best = r if best is None else min(best, r)
    return best


def volume_alpha(samples):
    t = 1.0
    for s in samples:
        t *= 1.0 - s[3]
    return 1.0 - t


class Checks:
    def __init__(self):
        self.failed = 0

    def check(self, ok, text):
        print(f"  {'ok  ' if ok else 'FAIL'} {text}")
        self.failed += 0 if ok else 1


def card_layer_total(deep):
    return sum(len(deep.card_layers(p)) for p in range(deep.w * deep.h))


def mean_card_layers(deep, name):
    picked = deep.region(name)
    return sum(len(deep.card_layers(p)) for p in picked) / max(1, len(picked)), picked


def check(out, natron, tight, moonray, count_tolerance):
    c = Checks()
    j = lambda name: os.path.join(out, name)
    batch = Deep(j(f"batch_{natron}_deep.exr"))
    prog = Deep(j("progressive_beauty.exr"))

    print(f"== segments (batch at deep_z_tolerance {natron})")
    for label, deep in (("batch", batch), ("progressive", prog)):
        inverted = sum(1 for px in deep.pixels for s in px if s[5] < s[4] - SEGMENT_EPS)
        segments = sum(len(deep.volume(p)) for p in range(deep.w * deep.h))
        c.check(segments > 0 and inverted == 0,
                f"{label}: {segments} volume segments with zback > z, {inverted} with zback < z")
        for name in REGIONS:
            if name == "both cards, no fog":
                continue
            picked = deep.region(name)
            missing = sum(1 for p in picked if not deep.volume(p))
            c.check(picked and missing == 0, f"{label} {name}: {len(picked)} px, {missing} without a fog segment")

    print("== flatten(deep) against the flat beauty")
    for label, deep, flat in (("batch", batch, j(f"batch_{natron}_main.exr")),
                              ("progressive", prog, j("progressive_hydra_color.exr"))):
        r = flatten_rmse(deep, flat)
        c.check(r is not None and r <= 1e-3, f"{label}: rgba rmse {r if r is None else f'{r:.6f}'} (<= 1e-3)")

    print("== fog behind the presence card is not clipped")
    for label, deep in (("batch", batch), ("progressive", prog)):
        alone = deep.region("fog only")
        reference = sum(volume_alpha(deep.volume(p)) for p in alone) / max(1, len(alone))
        c.check(reference > 0.2, f"{label}: fog alone has volume alpha {reference:.4f}")
        for name in BEHIND_CARDS:
            picked = deep.region(name)
            a = sum(volume_alpha(deep.volume(p)) for p in picked) / max(1, len(picked))
            ratio = a / reference if reference > 0 else 0.0
            c.check(0.9 <= ratio <= 1.1, f"{label} {name}: volume alpha {a:.4f}, {ratio:.3f} of fog alone")

    print("== presence layers")
    for label, deep in (("batch", batch), ("progressive", prog)):
        for name, expected in CARD_LAYERS.items():
            mean, picked = mean_card_layers(deep, name)
            exact = sum(1 for p in picked if len(deep.card_layers(p)) == expected)
            c.check(exact >= 0.95 * len(picked),
                    f"{label} {name}: {mean:.3f} card layers/px, {exact}/{len(picked)} px with {expected}")

    print(f"== batch and progressive agree within {count_tolerance:.0%}")
    for label, of in (("all samples", Deep.total), ("card layers", card_layer_total),
                      ("volume segments", lambda d: sum(len(d.volume(p)) for p in range(d.w * d.h)))):
        b, p = of(batch), of(prog)
        diff = abs(b - p) / max(1, b)
        c.check(diff <= count_tolerance, f"{label}: batch {b}, progressive {p} ({diff:.2%})")
    differing = sum(1 for a, b in zip(batch.pixels, prog.pixels) if len(a) != len(b))
    covered = sum(1 for a in batch.pixels if a)
    c.check(differing <= count_tolerance * max(1, covered),
            f"pixels whose sample counts differ: {differing} of {covered} covered")

    # MoonRay merges a pixel's samples by ray distance from the first one, which spreads across a
    # pixel even on a card facing the camera, so a tolerance below that spread gives a layer per
    # pixel sample rather than per surface. The right tolerance gives exactly one layer per card.
    print("== deep_z_tolerance")
    natron_layers = card_layer_total(batch)
    print(f"  info deep_z_tolerance {natron}: {batch.total()} samples, {natron_layers} card layers")
    per_card = []
    for name in ("front card + fog", "both cards, no fog", "back card + fog"):
        mean, picked = mean_card_layers(batch, name)
        exact = sum(1 for p in picked if len(batch.card_layers(p)) == CARD_LAYERS[name])
        per_card.append(exact >= 0.95 * len(picked))
        print(f"  info deep_z_tolerance {natron} {name}: {mean:.3f} card layers/px, {exact}/{len(picked)} px "
              f"with {CARD_LAYERS[name]}")
    c.check(all(per_card), f"Natron's {natron} gives one layer per card, the overlapping cards apart")
    for tol in (tight, moonray) + tuple(t for t in ("0.01",) if t not in (natron, tight, moonray)):
        other = Deep(j(f"batch_{tol}_deep.exr"))
        print(f"  info deep_z_tolerance {tol}: {other.total()} samples, {card_layer_total(other)} card layers, "
              f"{mean_card_layers(other, 'both cards, no fog')[0]:.3f} layers/px where the cards overlap")
        if tol == tight:
            split = mean_card_layers(other, "front card + fog")[0]
            c.check(split > 1.5, f"{tol} splits the front card into {split:.3f} layers/px; if not, the probe "
                                 "cannot see a tolerance too small for one layer per surface")
        if tol == moonray:
            merged = mean_card_layers(other, "both cards, no fog")[0]
            c.check(merged < 1.5, f"MoonRay's {tol} merges the overlapping cards ({merged:.3f} layers/px); "
                                  "if not, the cards are too far apart to test the tolerance")

    print(f"checks: {'all passed' if c.failed == 0 else f'{c.failed} failed'}")
    return 0 if c.failed == 0 else 1


def main(argv):
    if len(argv) == 3 and argv[1] == "scene":
        return scene(argv[2])
    if len(argv) >= 6 and argv[1] == "check":
        count_tolerance = 0.05
        rest = argv[6:]
        if rest[:1] == ["--count-tolerance"] and len(rest) == 2:
            count_tolerance = float(rest[1])
        elif rest:
            print(f"unknown arguments {rest}")
            return 2
        return check(argv[2], argv[3], argv[4], argv[5], count_tolerance)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
