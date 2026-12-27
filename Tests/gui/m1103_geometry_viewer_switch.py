"""The 3D viewer through a USD mesh's whole round trip into geometry and back.

A small USD file is written to $NATRON_GUI_TEST_OUT: one mesh, /World/Plane, of four quads with faceVarying normals,
a faceVarying st primvar, a bound UsdPreviewSurface and one face subset bound to another, in the default project's
up axis and units so that USDRead warns of no difference. USDRead reads it with Initial
Draw set to Geometry (Load Payloads); USDToGeo turns the mesh into geometry, a GeoAttribPromote moves N through each
class and then renames it away, and a GeoNormals adds normals to each target. Last the viewer switches between USDRead
and USDToGeo, which puts the USD mesh and geometry at its path in turn.

After each step, once the view has synced, the mesh must be drawn and not black, the view must report no error, and
natron.log must hold no shader error (redeclared, redefined) or Failed verification. Screenshots go to
$NATRON_GUI_TEST_OUT as m1103_<step>.png.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SYNC_TIMEOUT_S = 60.0
STABLE_S = 1.5
SETTLE_MS = 1500
GEOMETRY_LOAD_PAYLOADS = 4
PROMOTE_POINT, PROMOTE_VERTEX, PROMOTE_PRIMITIVE, PROMOTE_DETAIL = 0, 1, 2, 3
NORMALS_TO_POINTS, NORMALS_TO_VERTICES, NORMALS_TO_PRIMITIVES = 0, 1, 2
SWITCHES = 4
# A channel the mesh must reach, and how far its centre must stand from the background.
NOT_BLACK = 25
FROM_BACKGROUND = 12
LOG_ERRORS = ("redeclared", "redefined", "Failed verification")

USDA = """#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "World"
{
    def Mesh "Plane" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        int[] faceVertexCounts = [4, 4, 4, 4]
        int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4, 3, 4, 7, 6, 4, 5, 8, 7]
        point3f[] points = [(-1, -1, 0), (0, -1, 0), (1, -1, 0), (-1, 0, 0), (0, 0, 0), (1, 0, 0), (-1, 1, 0), (0, 1, 0), (1, 1, 0)]
        normal3f[] normals = [%(normals)s] (
            interpolation = "faceVarying"
        )
        texCoord2f[] primvars:st = [%(st)s] (
            interpolation = "faceVarying"
        )
        uniform token subdivisionScheme = "none"
        uniform token subsetFamily:materialBind:familyType = "nonOverlapping"
        rel material:binding = </World/Looks/Clay>

        def GeomSubset "Corner" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [3]
            rel material:binding = </World/Looks/Paint>
        }
    }

    def Scope "Looks"
    {
        def Material "Clay"
        {
            token outputs:surface.connect = </World/Looks/Clay/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.8, 0.45, 0.3)
                float inputs:roughness = 0.6
                token outputs:surface
            }
        }

        def Material "Paint"
        {
            token outputs:surface.connect = </World/Looks/Paint/Surface.outputs:surface>

            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.3, 0.6, 0.85)
                float inputs:roughness = 0.4
                token outputs:surface
            }
        }
    }
}
"""


def write_asset(path):
    # Each face's corners, in faceVertexIndices order, tilted apart so that faceVarying normals differ per corner.
    corners = [(-1, -1), (0, -1), (0, 0), (-1, 0), (0, -1), (1, -1), (1, 0), (0, 0),
               (-1, 0), (0, 0), (0, 1), (-1, 1), (0, 0), (1, 0), (1, 1), (0, 1)]
    normals = []
    st = []
    for i, (x, y) in enumerate(corners):
        tilt = 0.2 if i % 2 == 0 else -0.2
        length = (tilt * tilt * 2 + 1.0) ** 0.5
        normals.append("(%g, %g, %g)" % (tilt / length, tilt / length, 1.0 / length))
        st.append("(%g, %g)" % ((x + 1) * 0.5, (y + 1) * 0.5))
    with open(path, "w") as f:
        f.write(USDA % {"normals": ", ".join(normals), "st": ", ".join(st)})


try:
    import NatronEngine
    from PySide6.QtCore import Qt
    from PySide6.QtTest import QTest

    from guitest import OUT, check, finish, node_error, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of
    from view_pixels_util import centre_against_background, grab

    asset = os.path.join(OUT, "m1103_plane.usda")
    write_asset(asset)
    log_path = os.path.join(OUT, "natron.log")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getScriptName(), name))
        return p

    read = make("USDRead", 0, 0)
    param(read, "initialDraw").setValue(GEOMETRY_LOAD_PAYLOADS)
    param(read, "filename").setValue(asset)
    to_geo = make("USDToGeo", 0, 120)
    param(to_geo, "primPattern").setValue("/World/Plane")
    require(to_geo.connectInput(0, read), "connect USDRead into USDToGeo")
    promote = make("GeoAttribPromote", 0, 240)
    require(promote.connectInput(0, to_geo), "connect USDToGeo into GeoAttribPromote")
    param(promote, "originalName").setValue("N")
    param(promote, "originalClass").setValue(PROMOTE_VERTEX)
    param(promote, "newClass").setValue(PROMOTE_VERTEX)
    normals = make("GeoNormals", 0, 360)
    require(normals.connectInput(0, promote), "connect GeoAttribPromote into GeoNormals")
    graph = (read, to_geo, promote, normals)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(250, 480)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        if v is None:
            return False
        v.update()
        return (bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneOutOfDate") and not v.property("natronSceneError"))

    def stays(predicate):
        """A poll true once predicate has held for STABLE_S: the view reads as synced for a moment after an edit,
        before the node's new output reaches it."""
        since = [None]

        def poll():
            if not predicate():
                since[0] = None
                return False
            if since[0] is None:
                since[0] = time.time()
            return time.time() - since[0] >= STABLE_S

        return poll

    def log_errors():
        if not os.path.isfile(log_path):
            return []
        with open(log_path, errors="replace") as f:
            return [line.rstrip() for line in f if any(e in line for e in LOG_ERRORS)]

    def show(node):
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, node), "connect the Viewer to " + node.getScriptName())

    def step(name, no_op=None):
        """no_op: a node this step leaves with nothing to do, whose warning saying so is expected."""
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", stays(scene_drawn), SYNC_TIMEOUT_S)
        check(ok, "%s: the view syncs and shows the scene (error %r)" % (name, prop("natronSceneError")))
        yield ("sleep", SETTLE_MS)
        v = view()
        if v is None:
            check(False, "%s: a scene view is up" % name)
            return
        centre, background, difference = centre_against_background(grab(v))
        report("NOTE %s: centre %r, background %r" % (name, centre, background))
        check(max(centre) >= NOT_BLACK, "%s: the mesh is not black (centre %r)" % (name, centre))
        check(difference >= FROM_BACKGROUND, "%s: the mesh is drawn (centre %r, background %r)" % (name, centre, background))
        failing = [n.getScriptName() for n in graph
                   if node_error(n) and not (n is no_op and "nothing was promoted" in node_error(n))]
        check(not failing, "%s: no node reports an error (%r)" % (name, failing))
        errors = log_errors()
        check(not errors, "%s: natron.log holds no shader or verification error (%r)" % (name, errors[:3]))
        shot("m1103_%s.png" % name)

    def steps():
        section("USD mesh into geometry")
        show(to_geo)
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, SYNC_TIMEOUT_S)
        require(ok, "the scene view shows USDToGeo (%r)" % prop("natronSceneError"))
        v = view()
        v.activateWindow()
        v.setFocus()
        if v.property("natronSceneShowGrid"):
            QTest.keyClick(v, Qt.Key_G, Qt.ControlModifier)
        QTest.keyClick(v, Qt.Key_A)
        yield from step("usdtogeo")

        section("normals through each class")
        show(promote)
        previous = None
        # A result served from the geometry cache keeps the warning of the last render, so the step after a no-op still shows it.
        for i, cls in enumerate((PROMOTE_POINT, PROMOTE_PRIMITIVE, PROMOTE_DETAIL, PROMOTE_VERTEX, PROMOTE_POINT, PROMOTE_VERTEX)):
            param(promote, "newClass").setValue(cls)
            no_op = promote if (cls == PROMOTE_VERTEX or previous == PROMOTE_VERTEX) else None
            yield from step("promote%d_class%d" % (i, cls), no_op)
            previous = cls
        param(promote, "newClass").setValue(PROMOTE_POINT)
        param(promote, "changeNewName").setValue(True)
        param(promote, "newName").setValue("notNormals")
        yield from step("normals_renamed")

        section("normals added to each target")
        show(normals)
        for i, target in enumerate((NORMALS_TO_POINTS, NORMALS_TO_VERTICES, NORMALS_TO_PRIMITIVES, NORMALS_TO_VERTICES)):
            param(normals, "addNormalsTo").setValue(target)
            yield from step("normals%d_target%d" % (i, target))

        section("USDRead and USDToGeo in turn")
        for i in range(SWITCHES):
            show(read)
            yield from step("switch%d_usdread" % i)
            show(to_geo)
            yield from step("switch%d_usdtogeo" % i)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
