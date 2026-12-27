"""Two cubes, one with faceVarying normals and one with uniform normals, stay lit and keep their own
constant colours through a GeoMerge.

Graph: USDRead1 (a file written to the work dir: /World/Face with faceVarying normals and
/World/Flat with uniform normals, coloured red and green by a constant displayColor; Initial Draw:
Geometry (Load Payloads)) -> two USDToGeo nodes (Prim Pattern /World/Face and /World/Flat) ->
GeoMerge (Face on input 0, Flat on input 1) -> GeoToUSD (Create Prims, no Scene input). Viewer1
shows the GeoMerge, then the GeoToUSD. The GeoToUSD's stage is read by flattening it to a .usda
through a probe USDWrite and opening it with pxr.

Checks, for the GeoMerge and the GeoToUSD:
 1. after framing the scene, each cube's own colour covers a fair part of the 3D view, so each
    cube is lit and neither took the other's colour;
 2. almost none of what is drawn over the background is black.
And for the GeoToUSD's stage:
 3. each cube's mesh has as many normals as its interpolation needs, and none of them is zero;
 4. each cube's displayColor holds only its own colour.

Screenshots: m1107_merge.png, m1107_to_usd.png (full window).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 1500
FRAME = 1
# Pixels of a cube's colour, out of a view about 1000 pixels across: a lit cube that fills a third
# of the width covers tens of thousands.
MIN_LIT_PIXELS = 400
MAX_BLACK_FRACTION = 0.05
BLACK_MAX = 12
BACKGROUND_DIFF = 24

UNIT_POINTS = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)]
FACES = [[0, 3, 2, 1], [4, 5, 6, 7], [0, 1, 5, 4], [1, 2, 6, 5], [2, 3, 7, 6], [3, 0, 4, 7]]
FACE_NORMALS = [(0, 0, -1), (0, 0, 1), (0, -1, 0), (1, 0, 0), (0, 1, 0), (-1, 0, 0)]
CUBES = [
    ("Face", "faceVarying", -2.0, (0.8, 0.1, 0.1), 0),
    ("Flat", "uniform", 2.0, (0.1, 0.8, 0.1), 1),
]


def vec(v):
    return "(%g, %g, %g)" % tuple(v)


def vecs(values):
    return "[" + ", ".join(vec(v) for v in values) + "]"


def normals_for(interpolation):
    if interpolation == "faceVarying":
        return [n for n in FACE_NORMALS for _ in range(4)]
    if interpolation == "uniform":
        return list(FACE_NORMALS)
    s = 1.0 / math.sqrt(3.0)
    return [tuple(s * (2 * c - 1) for c in p) for p in UNIT_POINTS]


def cube_text(name, interpolation, offset, colour):
    points = [(offset + 2 * (p[0] - 0.5), 2 * (p[1] - 0.5), 2 * (p[2] - 0.5)) for p in UNIT_POINTS]
    return """    def Mesh "%s"
    {
        uniform token subdivisionScheme = "none"
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = %s
        point3f[] points = %s
        normal3f[] normals = %s (
            interpolation = "%s"
        )
        color3f[] primvars:displayColor = [%s] (
            interpolation = "constant"
        )
    }
""" % (name, "[" + ", ".join(str(i) for f in FACES for i in f) + "]", vecs(points),
       vecs(normals_for(interpolation)), interpolation, vec(colour))


# Each USDToGeo reads its constant colour onto the detail; the merge has to keep both.
SCENE = ('#usda 1.0\n(\n    upAxis = "Y"\n)\n\ndef Xform "World"\n{\n'
         + "".join(cube_text(n, i, o, c) for n, i, o, c, _ in CUBES) + "}\n")

try:
    from pxr import Usd, UsdGeom
    from PySide6.QtCore import QMetaObject
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    from guitest import OUT, check, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    scene_path = os.path.join(work_dir, "m1107_cubes.usda")
    with open(scene_path, "w") as f:
        f.write(SCENE)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    read.getParam("initialDraw").setValue(4)
    read.getParam("filename").setValue(scene_path)
    face_geo = make("USDToGeo", -100, 100)
    face_geo.getParam("primPattern").setValue("/World/Face")
    flat_geo = make("USDToGeo", 100, 100)
    flat_geo.getParam("primPattern").setValue("/World/Flat")
    merge = make("GeoMerge", 0, 200)
    to_usd = make("GeoToUSD", 0, 300)
    to_usd.getParam("mode").setValue(1)
    require(face_geo.connectInput(0, read), "connect the Face USDToGeo to the USDRead")
    require(flat_geo.connectInput(0, read), "connect the Flat USDToGeo to the USDRead")
    require(merge.connectInput(0, face_geo), "connect the Face USDToGeo to the GeoMerge")
    require(merge.connectInput(1, flat_geo), "connect the Flat USDToGeo to the GeoMerge")
    require(to_usd.connectInput(0, merge), "connect the GeoToUSD to the GeoMerge")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(250, 100)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 450, 200)
    probe.getParam("exportMode").setValue(2)  # flattened

    def read_stage(source, name):
        path = os.path.join(work_dir, "m1107_%s.usda" % name)
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, FRAME, FRAME)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and not v.property("natronSceneComposing"))

    def framed():
        v = view()
        value = v.property("natronSceneFramedBounds") if v is not None else None
        return bool(value) and len(value) == 6

    def crop():
        v = view()
        if v is None:
            return None
        v.update()
        v.repaint()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def tally(image):
        """Pixels of each cube's colour, black pixels, and pixels that differ from the background."""
        corner = image.pixelColor(2, 2)
        background = (corner.red(), corner.green(), corner.blue())
        lit = [0] * len(CUBES)
        black = 0
        drawn = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                c = image.pixelColor(x, y)
                rgb = (c.red(), c.green(), c.blue())
                if max(abs(a - b) for a, b in zip(rgb, background)) < BACKGROUND_DIFF:
                    continue
                drawn += 1
                if max(rgb) <= BLACK_MAX:
                    black += 1
                    continue
                for k in range(len(CUBES)):
                    others = [rgb[j] for j in range(3) if j != k]
                    if rgb[k] >= 40 and rgb[k] > 2 * max(others):
                        lit[k] += 1
        return lit, black, drawn, background

    def check_lit(label, source, shot_name):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, source), "%s: connect the Viewer" % label)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "%s: the 3D view draws the cubes" % label, repr(v.property("natronSceneError")) if v else "no scene view")
        v.setProperty("natronSceneFramedBounds", None)
        QMetaObject.invokeMethod(v, "frameScene")
        ok = yield ("until", framed, POLL_TIMEOUT_S)
        check(ok, "%s: the 3D view frames the cubes" % label)
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        shot(shot_name)
        image = crop()
        require(image is not None, "%s: the 3D view can be grabbed" % label)
        lit, black, drawn, background = tally(image)
        report("NOTE %s: background %r, drawn %d, black %d, lit %r" % (label, background, drawn, black, lit))
        for name, _, _, _, k in CUBES:
            check(lit[k] >= MIN_LIT_PIXELS, "%s: the %s cube is lit (%d pixels of its colour)" % (label, name, lit[k]))
        check(drawn > 0 and black <= MAX_BLACK_FRACTION * drawn,
              "%s: no cube is black (%d of %d drawn pixels are black)" % (label, black, drawn))

    def check_normals(stage):
        for name, interpolation, _, _, _ in CUBES:
            path = "/World/" + name
            mesh = UsdGeom.Mesh(stage.GetPrimAtPath(path))
            if not mesh:
                check(False, "the GeoToUSD writes a mesh at %s" % path)
                continue
            normals = mesh.GetNormalsAttr().Get(Usd.TimeCode(FRAME)) or []
            primvar = UsdGeom.PrimvarsAPI(mesh.GetPrim()).GetPrimvar("normals")
            if primvar and primvar.HasAuthoredValue():
                normals = primvar.ComputeFlattened(Usd.TimeCode(FRAME)) or []
                written = primvar.GetInterpolation()
            else:
                written = mesh.GetNormalsInterpolation()
            needed = {"faceVarying": 24, "uniform": 6, "vertex": 8, "varying": 8, "constant": 1}.get(written)
            report("NOTE %s: %d normals, %s" % (path, len(normals), written))
            check(needed is not None and len(normals) == needed,
                  "%s: %d normals for %s interpolation" % (path, len(normals), written))
            zero = [i for i, n in enumerate(normals) if abs(n[0]) + abs(n[1]) + abs(n[2]) < 1e-6]
            check(len(normals) > 0 and not zero, "%s: no normal is zero (zero at %r)" % (path, zero[:8]))

    def check_colours(stage):
        for name, _, _, colour, _ in CUBES:
            path = "/World/" + name
            prim = stage.GetPrimAtPath(path)
            primvar = UsdGeom.PrimvarsAPI(prim).GetPrimvar("displayColor") if prim else None
            if not primvar or not primvar.HasAuthoredValue():
                check(False, "%s: the GeoToUSD writes a displayColor" % path)
                continue
            values = primvar.ComputeFlattened(Usd.TimeCode(FRAME)) or []
            report("NOTE %s: %d displayColor values, %s" % (path, len(values), primvar.GetInterpolation()))
            wrong = [i for i, c in enumerate(values) if max(abs(c[j] - colour[j]) for j in range(3)) > 1e-4]
            check(len(values) > 0 and not wrong,
                  "%s: displayColor is only %s (other values at %r)" % (path, vec(colour), wrong[:8]))

    def steps():
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        yield from check_lit("GeoMerge", merge, "m1107_merge.png")
        yield from check_lit("GeoToUSD", to_usd, "m1107_to_usd.png")
        stage = read_stage(to_usd, "to_usd")
        require(stage is not None, "the GeoToUSD flattens to a file")
        check_normals(stage)
        check_colours(stage)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
