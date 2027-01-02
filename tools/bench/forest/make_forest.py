"""Writes a synthetic forest stage for the 3D viewer benchmark.

  python3 tools/bench/forest/make_forest.py [--out build/bench/forest/forest.usdc] [--seed 1]
          [--instances 1000000] [--tris-per-tree 1000000] [--prototypes 10] [--nested 0]
          [--terrain-size 4000] [--terrain-res 1024] [--proxy-sides 12]

Needs the pxr Python module and nothing else (no numpy). The stage, Y up, one unit a metre:

  /World                          Xform, the default prim
    Terrain                       Mesh, a --terrain-size square heightfield of --terrain-res cells a side
    Forest                        PointInstancer of --instances trees over the terrain
      Prototypes/Tree_<k>         instanceable references to /Trees/Tree_<k>
  /Trees/Tree_<k>                 class prims, each tree written once:
    Render                        purpose render, proxyPrim -> Proxy
      Branches                    recursive branch cylinders, about 30% of --tris-per-tree
      Leaves                      leaf cards (quads), the rest
    Proxy                         purpose proxy, a trunk and a double-cone crown

With --nested N, Forest instances N PointInstancers (Prototypes/Patch_<i>), each holding
--instances / N trees in its own tile of the terrain, with its own instanceable references to the
same /Trees. Everything is drawn from --seed, so the same arguments write the same file.

Prints one summary line: instances, triangles per prototype, terrain triangles, the instanced
triangle total (what Full draw has to draw), the file size and the time taken.
"""
import argparse
import array
import math
import os
import random
import sys
import time

from pxr import Gf, Sdf, Usd, UsdGeom, Vt

BARK = (0.33, 0.22, 0.13)
TERRAIN_COLOUR = (0.30, 0.36, 0.20)
FOLIAGE_AREA_M2 = 300.0
BRANCH_SHARE = 0.3
TRIS_PER_SEGMENT = 120
MAX_SIDES = 16


def normalized(v):
    length = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
    return (v[0] / length, v[1] / length, v[2] / length)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def frame_of(d):
    helper = (1.0, 0.0, 0.0) if abs(d[1]) > 0.9 else (0.0, 1.0, 0.0)
    u = normalized(cross(d, helper))
    return u, cross(d, u)


class MeshBuilder(object):
    """Points and quads in flat arrays, which Vt takes through the buffer protocol without a Python
    object per point."""

    def __init__(self):
        self.points = array.array("f")
        self.indices = array.array("i")
        self.quads = 0
        self.low = [float("inf")] * 3
        self.high = [float("-inf")] * 3

    def point(self, x, y, z):
        self.points.extend((x, y, z))
        low, high = self.low, self.high
        if x < low[0]:
            low[0] = x
        if x > high[0]:
            high[0] = x
        if y < low[1]:
            low[1] = y
        if y > high[1]:
            high[1] = y
        if z < low[2]:
            low[2] = z
        if z > high[2]:
            high[2] = z

    def count(self):
        return len(self.points) // 3

    def quad(self, a, b, c, d):
        self.indices.extend((a, b, c, d))
        self.quads += 1

    def triangles(self):
        return self.quads * 2

    def write(self, stage, path, colour, double_sided=False):
        mesh = UsdGeom.Mesh.Define(stage, path)
        mesh.CreatePointsAttr(Vt.Vec3fArray.FromBuffer(self.points))
        mesh.CreateFaceVertexCountsAttr(Vt.IntArray(self.quads, 4))
        mesh.CreateFaceVertexIndicesAttr(Vt.IntArray.FromBuffer(self.indices))
        mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
        mesh.CreateDoubleSidedAttr(double_sided)
        mesh.CreateExtentAttr(Vt.Vec3fArray([Gf.Vec3f(*self.low), Gf.Vec3f(*self.high)]))
        mesh.CreateDisplayColorPrimvar(UsdGeom.Tokens.constant).Set(Vt.Vec3fArray([Gf.Vec3f(*colour)]))
        return mesh


class Segment(object):
    __slots__ = ("start", "direction", "length", "radius", "tip_radius", "children")

    def __init__(self, start, direction, length, radius, tip_radius):
        self.start = start
        self.direction = direction
        self.length = length
        self.radius = radius
        self.tip_radius = tip_radius
        self.children = 0

    def at(self, t):
        s, d, l = self.start, self.direction, self.length * t
        return (s[0] + d[0] * l, s[1] + d[1] * l, s[2] + d[2] * l)


def skeleton(rng, segments_wanted):
    """Branches grown breadth first, so stopping at any count still leaves a balanced tree."""
    trunk = Segment((0.0, 0.0, 0.0), (0.0, 1.0, 0.0), rng.uniform(6.0, 10.0), rng.uniform(0.25, 0.45), 0.0)
    trunk.tip_radius = trunk.radius * 0.6
    segments = [trunk]
    queue = [trunk]
    head = 0
    while len(segments) < segments_wanted and head < len(queue):
        parent = queue[head]
        head += 1
        for _ in range(rng.randint(2, 4)):
            if len(segments) >= segments_wanted:
                break
            t = rng.uniform(0.45, 1.0)
            u, v = frame_of(parent.direction)
            tilt = math.radians(rng.uniform(25.0, 55.0))
            turn = rng.uniform(0.0, 2.0 * math.pi)
            side = (u[0] * math.cos(turn) + v[0] * math.sin(turn), u[1] * math.cos(turn) + v[1] * math.sin(turn),
                    u[2] * math.cos(turn) + v[2] * math.sin(turn))
            pd = parent.direction
            d = normalized((pd[0] * math.cos(tilt) + side[0] * math.sin(tilt),
                            pd[1] * math.cos(tilt) + side[1] * math.sin(tilt) + 0.15,
                            pd[2] * math.cos(tilt) + side[2] * math.sin(tilt)))
            radius = (parent.radius + (parent.tip_radius - parent.radius) * t) * 0.65
            child = Segment(parent.at(t), d, parent.length * rng.uniform(0.6, 0.78), radius, radius * 0.55)
            parent.children += 1
            segments.append(child)
            queue.append(child)
    return segments


def tube(builder, segment, sides, sections):
    u, v = frame_of(segment.direction)
    ring = [(math.cos(2.0 * math.pi * i / sides), math.sin(2.0 * math.pi * i / sides)) for i in range(sides)]
    first = builder.count()
    for j in range(sections + 1):
        t = j / float(sections)
        c = segment.at(t)
        r = segment.radius + (segment.tip_radius - segment.radius) * t
        for cs, sn in ring:
            builder.point(c[0] + (u[0] * cs + v[0] * sn) * r, c[1] + (u[1] * cs + v[1] * sn) * r,
                          c[2] + (u[2] * cs + v[2] * sn) * r)
    for j in range(sections):
        row, above = first + j * sides, first + (j + 1) * sides
        for i in range(sides):
            n = (i + 1) % sides
            builder.quad(row + i, row + n, above + n, above + i)


def cards(builder, rng, segments, count):
    tips = [s for s in segments if s.children == 0] or segments
    size = min(0.6, max(0.03, math.sqrt(FOLIAGE_AREA_M2 / max(count, 1))))
    half = size * 0.5
    gauss = rng.gauss
    for n in range(count):
        s = tips[n % len(tips)]
        c = s.at(rng.uniform(0.2, 1.0))
        spread = s.length * 0.25
        c = (c[0] + gauss(0.0, spread), c[1] + gauss(0.0, spread), c[2] + gauss(0.0, spread))
        normal = normalized((gauss(0.0, 1.0), gauss(0.0, 1.0), gauss(0.0, 1.0)))
        a, b = frame_of(normal)
        first = builder.count()
        for sa, sb in ((-half, -half), (half, -half), (half, half), (-half, half)):
            builder.point(c[0] + a[0] * sa + b[0] * sb, c[1] + a[1] * sa + b[1] * sb, c[2] + a[2] * sa + b[2] * sb)
        builder.quad(first, first + 1, first + 2, first + 3)


def proxy(low, high, sides, trunk):
    """A trunk and a double cone around the crown's bounds, a few hundred triangles at most."""
    builder = MeshBuilder()
    crown_low = max(low[1], trunk.length * 0.5)
    radius = max(abs(low[0]), abs(high[0]), abs(low[2]), abs(high[2]), 0.5)
    trunk_r = trunk.radius
    ring = [(math.cos(2.0 * math.pi * i / sides), math.sin(2.0 * math.pi * i / sides)) for i in range(sides)]
    for y, r in ((0.0, trunk_r), (crown_low, trunk_r), (crown_low, radius * 0.3),
                 (crown_low + (high[1] - crown_low) * 0.4, radius), (high[1], radius * 0.05)):
        for cs, sn in ring:
            builder.point(cs * r, y, sn * r)
    for j in range(4):
        for i in range(sides):
            n = (i + 1) % sides
            builder.quad(j * sides + i, j * sides + n, (j + 1) * sides + n, (j + 1) * sides + i)
    return builder


def write_tree(stage, path, rng, tris_wanted, proxy_sides, leaf_colour):
    segments_wanted = max(8, min(4000, tris_wanted // 400))
    branch_tris = max(2 * 3 * segments_wanted, int(tris_wanted * BRANCH_SHARE))
    quads_per_segment = max(3, branch_tris // (2 * segments_wanted))
    sides = max(3, min(MAX_SIDES, quads_per_segment))
    sections = max(1, int(round(quads_per_segment / float(sides))))
    segments = skeleton(rng, segments_wanted)
    branches = MeshBuilder()
    for segment in segments:
        tube(branches, segment, sides, sections)
    leaves = MeshBuilder()
    cards(leaves, rng, segments, max(1, (tris_wanted - branches.triangles()) // 2))

    tree = stage.CreateClassPrim(path)
    tree.SetTypeName("Xform")
    Usd.ModelAPI(tree).SetKind("component")
    render = UsdGeom.Xform.Define(stage, path.AppendChild("Render"))
    render.CreatePurposeAttr(UsdGeom.Tokens.render)
    branches.write(stage, render.GetPath().AppendChild("Branches"), BARK)
    leaves.write(stage, render.GetPath().AppendChild("Leaves"), leaf_colour, double_sided=True)
    low = [min(a, b) for a, b in zip(branches.low, leaves.low)]
    high = [max(a, b) for a, b in zip(branches.high, leaves.high)]
    stand_in = proxy(low, high, proxy_sides, segments[0])
    proxy_mesh = stand_in.write(stage, path.AppendChild("Proxy"), leaf_colour)
    proxy_mesh.CreatePurposeAttr(UsdGeom.Tokens.proxy)
    UsdGeom.Imageable(render.GetPrim()).SetProxyPrim(proxy_mesh.GetPrim())
    UsdGeom.ModelAPI(tree).SetExtentsHint(Vt.Vec3fArray([Gf.Vec3f(*low), Gf.Vec3f(*high)]))
    return branches.triangles() + leaves.triangles(), stand_in.triangles(), (low, high)


class Terrain(object):
    def __init__(self, rng, size):
        self.size = size
        self.waves = []
        for octave in range(5):
            wavelength = size / (1.5 * 2.2 ** octave)
            angle = rng.uniform(0.0, math.pi)
            k = 2.0 * math.pi / wavelength
            self.waves.append((k * math.cos(angle), k * math.sin(angle), rng.uniform(0.0, 2.0 * math.pi),
                               60.0 / 2.0 ** octave))

    def height(self, x, z):
        return sum(a * math.sin(kx * x + kz * z + phase) for kx, kz, phase, a in self.waves)

    def write(self, stage, path, res):
        builder = MeshBuilder()
        half = self.size * 0.5
        step = self.size / res
        for j in range(res + 1):
            z = -half + j * step
            for i in range(res + 1):
                x = -half + i * step
                builder.point(x, self.height(x, z), z)
        for j in range(res):
            row, above = j * (res + 1), (j + 1) * (res + 1)
            for i in range(res):
                builder.quad(row + i, above + i, above + i + 1, row + i + 1)
        builder.write(stage, path, TERRAIN_COLOUR)
        return builder.triangles()


def scatter(rng, terrain, count, x0, z0, x1, z1, prototypes):
    positions = array.array("f")
    scales = array.array("f")
    indices = array.array("i")
    orientations = []
    for _ in range(count):
        x, z = rng.uniform(x0, x1), rng.uniform(z0, z1)
        positions.extend((x, terrain.height(x, z), z))
        s = rng.uniform(0.7, 1.3)
        scales.extend((s, s, s))
        yaw = rng.uniform(0.0, math.pi)
        orientations.append(Gf.Quath(math.cos(yaw), 0.0, math.sin(yaw), 0.0))
        indices.append(rng.randrange(prototypes))
    return positions, orientations, scales, indices


def point_instancer(stage, path, prototype_targets, positions, orientations, scales, indices):
    instancer = UsdGeom.PointInstancer.Define(stage, path)
    instancer.CreatePrototypesRel().SetTargets(prototype_targets)
    instancer.CreatePositionsAttr(Vt.Vec3fArray.FromBuffer(positions))
    instancer.CreateOrientationsAttr(Vt.QuathArray(orientations))
    instancer.CreateScalesAttr(Vt.Vec3fArray.FromBuffer(scales))
    instancer.CreateProtoIndicesAttr(Vt.IntArray.FromBuffer(indices))
    return instancer


def tree_references(stage, prototypes_path, count):
    targets = []
    for k in range(count):
        ref = stage.DefinePrim(prototypes_path.AppendChild("Tree_%d" % k))
        ref.GetReferences().AddInternalReference(Sdf.Path("/Trees/Tree_%d" % k))
        ref.SetInstanceable(True)
        targets.append(ref.GetPath())
    return targets


def instancer_extent(instancer, bounds, positions, scales, indices):
    """The instancer's extent from each prototype's bounds, as its schema asks for an authored extent and
    ComputeExtent on a million instances would compose every prototype again."""
    low = [float("inf")] * 3
    high = [float("-inf")] * 3
    reach = [max(abs(b[0][0]), abs(b[1][0]), abs(b[0][2]), abs(b[1][2])) for b in bounds]
    for n, proto in enumerate(indices):
        s = scales[3 * n]
        x, y, z = positions[3 * n], positions[3 * n + 1], positions[3 * n + 2]
        r = reach[proto] * s
        lo_y, hi_y = bounds[proto][0][1] * s, bounds[proto][1][1] * s
        low[0], high[0] = min(low[0], x - r), max(high[0], x + r)
        low[1], high[1] = min(low[1], y + lo_y), max(high[1], y + hi_y)
        low[2], high[2] = min(low[2], z - r), max(high[2], z + r)
    instancer.CreateExtentAttr(Vt.Vec3fArray([Gf.Vec3f(*low), Gf.Vec3f(*high)]))
    return low, high


def tiles(count, size):
    columns = int(math.ceil(math.sqrt(count * 2.0)))
    rows = int(math.ceil(count / float(columns)))
    half = size * 0.5
    for i in range(count):
        c, r = i % columns, i // columns
        yield (-half + size * c / columns, -half + size * r / rows, -half + size * (c + 1) / columns, -half + size * (r + 1) / rows)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", default=os.path.join("build", "bench", "forest", "forest.usdc"),
                        help=".usdc (default) or .usda; .usda of the full forest is several GB of text")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--instances", type=int, default=1000000)
    parser.add_argument("--tris-per-tree", type=int, default=1000000)
    parser.add_argument("--prototypes", type=int, default=10)
    parser.add_argument("--nested", type=int, default=0, metavar="N",
                        help="N nested PointInstancers of --instances / N trees each (0: one flat instancer)")
    parser.add_argument("--terrain-size", type=float, default=4000.0, help="side of the terrain square, in metres")
    parser.add_argument("--terrain-res", type=int, default=1024, help="terrain cells a side (two triangles each)")
    parser.add_argument("--proxy-sides", type=int, default=12)
    args = parser.parse_args(argv)
    if args.instances < 1 or args.prototypes < 1 or args.tris_per_tree < 100 or args.terrain_res < 1 or args.proxy_sides < 3:
        parser.error("--instances and --prototypes need at least 1, --tris-per-tree 100, --terrain-res 1, --proxy-sides 3")
    if args.nested < 0 or args.nested > args.instances:
        parser.error("--nested is between 0 and --instances")

    started = time.time()
    out = os.path.abspath(args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    if os.path.exists(out):
        os.remove(out)
    stage = Usd.Stage.CreateNew(out)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, UsdGeom.LinearUnits.meters)
    world = UsdGeom.Xform.Define(stage, "/World")
    stage.SetDefaultPrim(world.GetPrim())
    Usd.ModelAPI(world).SetKind("assembly")

    rng = random.Random(args.seed)
    tree_tris, proxy_tris, bounds = [], [], []
    for k in range(args.prototypes):
        tree_rng = random.Random(rng.getrandbits(64))
        hue = tree_rng.uniform(0.0, 1.0)
        leaf = (0.12 + 0.10 * hue, 0.30 + 0.20 * (1.0 - hue), 0.08 + 0.06 * hue)
        tris, stand_in, bound = write_tree(stage, Sdf.Path("/Trees/Tree_%d" % k), tree_rng,
                                           args.tris_per_tree, args.proxy_sides, leaf)
        tree_tris.append(tris)
        proxy_tris.append(stand_in)
        bounds.append(bound)

    terrain = Terrain(random.Random(rng.getrandbits(64)), args.terrain_size)
    terrain_tris = terrain.write(stage, "/World/Terrain", args.terrain_res)

    forest_path = Sdf.Path("/World/Forest")
    scatter_rng = random.Random(rng.getrandbits(64))
    per_proto = [0] * args.prototypes
    half = args.terrain_size * 0.5
    if args.nested == 0:
        targets = tree_references(stage, forest_path.AppendPath("Prototypes"), args.prototypes)
        positions, orientations, scales, indices = scatter(scatter_rng, terrain, args.instances, -half, -half, half, half, args.prototypes)
        forest = point_instancer(stage, forest_path, targets, positions, orientations, scales, indices)
        instancer_extent(forest, bounds, positions, scales, indices)
        for proto in indices:
            per_proto[proto] += 1
    else:
        patch_targets = []
        low, high = [float("inf")] * 3, [float("-inf")] * 3
        base, extra = divmod(args.instances, args.nested)
        for i, (x0, z0, x1, z1) in enumerate(tiles(args.nested, args.terrain_size)):
            patch_path = forest_path.AppendPath("Prototypes/Patch_%d" % i)
            targets = tree_references(stage, patch_path.AppendPath("Prototypes"), args.prototypes)
            positions, orientations, scales, indices = scatter(scatter_rng, terrain, base + (1 if i < extra else 0), x0, z0, x1, z1,
                                                               args.prototypes)
            patch = point_instancer(stage, patch_path, targets, positions, orientations, scales, indices)
            patch_low, patch_high = instancer_extent(patch, bounds, positions, scales, indices)
            low = [min(a, b) for a, b in zip(low, patch_low)]
            high = [max(a, b) for a, b in zip(high, patch_high)]
            patch_targets.append(patch_path)
            for proto in indices:
                per_proto[proto] += 1
        identity = array.array("f", [0.0, 0.0, 0.0] * args.nested)
        forest = point_instancer(stage, forest_path, patch_targets, identity, [Gf.Quath(1.0, 0.0, 0.0, 0.0)] * args.nested,
                                 array.array("f", [1.0] * (3 * args.nested)), array.array("i", range(args.nested)))
        forest.CreateExtentAttr(Vt.Vec3fArray([Gf.Vec3f(*low), Gf.Vec3f(*high)]))

    stage.GetRootLayer().Save()
    instanced = sum(n * t for n, t in zip(per_proto, tree_tris))
    size_mb = os.path.getsize(out) / 1048576.0
    print("forest: %s instances %d%s prototypes %d tris/prototype %d-%d (mean %d, proxy %d) terrain tris %d "
          "instanced tris %d (%.3g) total tris %d file %.1f MB seed %d %.1f s"
          % (out, args.instances, " in %d nested instancers" % args.nested if args.nested else "", args.prototypes,
             min(tree_tris), max(tree_tris), sum(tree_tris) // len(tree_tris), max(proxy_tris), terrain_tris,
             instanced, float(instanced), instanced + terrain_tris, size_mb, args.seed, time.time() - started))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
