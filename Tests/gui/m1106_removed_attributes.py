"""Normals deleted after USDToGeo stay deleted in the scene GeoToUSD writes.

Graph: USDRead1 (a file written to the work dir: /World/Cube, a red cube whose vertex normals all
point inwards, so it draws mostly dark; subdivisionScheme "none", since Storm ignores the authored
normals of a subdivided mesh; Initial Draw: Geometry (Load Payloads)) -> USDToGeo (Prim Pattern
/World/Cube) -> GeoAttribDelete (Point Attributes N) -> GeoToUSD (Edit Source Prims), whose Scene
input is the USDRead too. Viewer1 shows the USDRead, then the GeoToUSD. The GeoToUSD's stage is read
by flattening it to a .usda through a probe USDWrite and opening it with pxr.

Checks:
 1. the USDRead draws the cube dark;
 2. the GeoToUSD, with Block Removed Attributes on, draws it lit, and its stage has no normals
    value on /World/Cube;
 3. with Block Removed Attributes off, the GeoToUSD draws it dark again, and the inward normals
    show through on its stage;
 4. with Block Removed Attributes back on, the GeoToUSD draws it lit.

Screenshots: m1106_read.png, m1106_blocked.png, m1106_unblocked.png, m1106_reblocked.png (full
window).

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
# Pixels of the cube's colour, out of a view about 1000 pixels across: a lit cube that fills a
# third of the width covers tens of thousands.
MIN_LIT_PIXELS = 400
# Shares of the drawn cube in its lit colour. Outward normals light about three quarters of it;
# the inward ones still light a rim where they turn toward the camera, about a tenth.
LIT_SHARE = 0.5
DARK_SHARE = 0.25
BACKGROUND_DIFF = 24

UNIT_POINTS = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)]
FACES = [[0, 3, 2, 1], [4, 5, 6, 7], [0, 1, 5, 4], [1, 2, 6, 5], [2, 3, 7, 6], [3, 0, 4, 7]]
COLOUR = (0.8, 0.1, 0.1)


def vec(v):
    return "(%g, %g, %g)" % tuple(v)


def vecs(values):
    return "[" + ", ".join(vec(v) for v in values) + "]"


def inward_normals():
    s = 1.0 / math.sqrt(3.0)
    return [tuple(-s * (2 * c - 1) for c in p) for p in UNIT_POINTS]


SCENE = """#usda 1.0
(
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Cube"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = %s
        point3f[] points = %s
        uniform token subdivisionScheme = "none"
        normal3f[] normals = %s (
            interpolation = "vertex"
        )
        color3f[] primvars:displayColor = [%s] (
            interpolation = "constant"
        )
    }
}
""" % ("[" + ", ".join(str(i) for f in FACES for i in f) + "]",
       vecs([tuple(2 * (c - 0.5) for c in p) for p in UNIT_POINTS]), vecs(inward_normals()), vec(COLOUR))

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
    scene_path = os.path.join(work_dir, "m1106_cube.usda")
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
    to_geo = make("USDToGeo", 0, 100)
    to_geo.getParam("primPattern").setValue("/World/Cube")
    delete = make("GeoAttribDelete", 0, 200)
    delete.getParam("pointAttributes").setValue("N")
    to_usd = make("GeoToUSD", 0, 300)
    to_usd.getParam("mode").setValue(0)
    block = to_usd.getParam("blockRemovedAttributes")
    require(block is not None, "the GeoToUSD has Block Removed Attributes")
    require(to_geo.connectInput(0, read), "connect the USDToGeo to the USDRead")
    require(delete.connectInput(0, to_geo), "connect the GeoAttribDelete to the USDToGeo")
    require(to_usd.connectInput(0, delete), "connect the GeoToUSD's Geometry input to the GeoAttribDelete")
    require(to_usd.connectInput(1, read), "connect the GeoToUSD's Scene input to the USDRead")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(250, 150)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 450, 300)
    probe.getParam("exportMode").setValue(2)  # flattened

    def read_stage(source, name):
        path = os.path.join(work_dir, "m1106_%s.usda" % name)
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, FRAME, FRAME)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def has_normals(stage):
        mesh = UsdGeom.Mesh(stage.GetPrimAtPath("/World/Cube"))
        check(bool(mesh), "the GeoToUSD's stage has a mesh at /World/Cube")
        return bool(mesh) and mesh.GetNormalsAttr().HasValue()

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
        """Pixels of the cube's lit colour, and pixels that differ from the background."""
        corner = image.pixelColor(2, 2)
        background = (corner.red(), corner.green(), corner.blue())
        lit = 0
        drawn = 0
        for y in range(0, image.height(), 2):
            for x in range(0, image.width(), 2):
                c = image.pixelColor(x, y)
                rgb = (c.red(), c.green(), c.blue())
                if max(abs(a - b) for a, b in zip(rgb, background)) < BACKGROUND_DIFF:
                    continue
                drawn += 1
                if rgb[0] >= 40 and rgb[0] > 2 * max(rgb[1], rgb[2]):
                    lit += 1
        return lit, drawn, background

    def check_view(label, source, shot_name, want_lit):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, source), "%s: connect the Viewer" % label)
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        v = view()
        require(ok, "%s: the 3D view draws the cube" % label, repr(v.property("natronSceneError")) if v else "no scene view")
        v.setProperty("natronSceneFramedBounds", None)
        QMetaObject.invokeMethod(v, "frameScene")
        ok = yield ("until", framed, POLL_TIMEOUT_S)
        check(ok, "%s: the 3D view frames the cube" % label)
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        shot(shot_name)
        image = crop()
        require(image is not None, "%s: the 3D view can be grabbed" % label)
        lit, drawn, background = tally(image)
        report("NOTE %s: background %r, drawn %d, lit %d" % (label, background, drawn, lit))
        share = float(lit) / drawn if drawn else 0.0
        if want_lit:
            check(lit >= MIN_LIT_PIXELS and share >= LIT_SHARE,
                  "%s: the cube is lit (%d of %d drawn pixels in its colour)" % (label, lit, drawn))
        else:
            check(drawn >= MIN_LIT_PIXELS and share < DARK_SHARE,
                  "%s: the cube is dark (%d of %d drawn pixels in its colour)" % (label, lit, drawn))

    def steps():
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        yield from check_view("USDRead", read, "m1106_read.png", False)

        block.setValue(True)
        yield from check_view("GeoToUSD, blocking", to_usd, "m1106_blocked.png", True)
        stage = read_stage(to_usd, "blocked")
        require(stage is not None, "the GeoToUSD flattens to a file")
        check(not has_normals(stage), "blocking: /World/Cube has no normals on the GeoToUSD's stage")

        block.setValue(False)
        yield from check_view("GeoToUSD, not blocking", to_usd, "m1106_unblocked.png", False)
        stage = read_stage(to_usd, "unblocked")
        require(stage is not None, "the GeoToUSD flattens to a file")
        check(has_normals(stage), "not blocking: the read normals show through on the GeoToUSD's stage")

        block.setValue(True)
        yield from check_view("GeoToUSD, blocking again", to_usd, "m1106_reblocked.png", True)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
