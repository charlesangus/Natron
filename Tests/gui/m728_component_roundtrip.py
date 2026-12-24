"""A component read in Component space sits at the origin, and edits to it go back where it was.

Graph: USDRead (a set written to the work dir: /set translated and rotated, holding /set/chair
translated and rotated, holding the seat Xform with an animated scale and its mesh with its own
translate) -> USDToGeo (prim pattern /set/chair, defaults: Gprims traversal, Unpack on,
Component space) -> GeoTransform -> GeoToUSD (defaults: Edit Source Prims; USDRead on its Scene
input). Viewer1 shows the USDToGeo. Stages are read by flattening a node to a .usda through a probe
USDWrite and opening it with pxr, at frame 1.

Checks:
 1. the 3D view draws the seat mesh in the chair's frame, near the origin and far from its world
    position: the world bounds of the viewer's stage (natronSceneFramedBounds, after framing it)
    are the component's, so the chair's and the set's transforms are neither baked in nor put
    back by the view;
 2. with no edit, the GeoToUSD's stage matches the input: the same prims, /set and /set/chair
    keep their ops, and the mesh keeps its points and world points;
 3. after a translate edit, /set and /set/chair keep their ops, the mesh is still a Mesh, and its
    world points are the originals moved by exactly the edit taken through the chair's frame;
 4. the GeoToUSD's node message lists the mesh as overlaid.

Screenshot: m728_component.png (full window, the chair in the 3D view).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

SETTLE_MS = 700
POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
FRAME = 1
LIFT = 2.0
TOLERANCE = 1e-4
MESH = "/set/chair/seat/mesh"

SCENE = """#usda 1.0
(
    metersPerUnit = 0.01
    upAxis = "Y"
)

def Xform "set"
{
    double3 xformOp:translate = (0, 0, 5)
    float xformOp:rotateY = 30
    uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateY"]

    def Xform "chair"
    {
        double3 xformOp:translate = (10, 0, 0)
        float xformOp:rotateZ = 90
        uniform token[] xformOpOrder = ["xformOp:translate", "xformOp:rotateZ"]

        def Xform "seat"
        {
            float3 xformOp:scale.timeSamples = {
                1: (2, 3, 1),
                10: (4, 3, 1),
            }
            uniform token[] xformOpOrder = ["xformOp:scale"]

            def Mesh "mesh"
            {
                double3 xformOp:translate = (1, 0, 0)
                uniform token[] xformOpOrder = ["xformOp:translate"]
                int[] faceVertexCounts = [4]
                int[] faceVertexIndices = [0, 1, 2, 3]
                point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
            }
        }
    }
}
"""

# The quad (0..1 in x and y), moved by the mesh's own translate (1, 0, 0) and the seat's frame-1
# scale (2, 3, 1).
COMPONENT_BOUNDS = (2.0, 0.0, 0.0, 4.0, 3.0, 0.0)

try:
    from pxr import Gf, Usd, UsdGeom
    from PySide6.QtCore import QMetaObject
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, viewer_up

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    scene_path = os.path.join(work_dir, "m728_set.usda")
    with open(scene_path, "w") as f:
        f.write(SCENE)

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    read = make("USDRead", 0, 0)
    read.getParam("filename").setValue(scene_path)
    to_geo = make("USDToGeo", 0, 100)
    to_geo.getParam("primPattern").setValue("/set/chair")
    transform = make("GeoTransform", 0, 200)
    translate = transform.getParam("translate")
    require(translate is not None, "GeoTransform has a translate parameter")
    to_usd = make("GeoToUSD", 0, 300)
    require(to_geo.connectInput(0, read), "connect the USDToGeo to the USDRead")
    require(transform.connectInput(0, to_geo), "connect the GeoTransform to the USDToGeo")
    require(to_usd.connectInput(0, transform), "connect the GeoTransform to the GeoToUSD Geometry input")
    require(to_usd.connectInput(1, read), "connect the USDRead to the GeoToUSD Scene input")

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(250, 150)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    probe = make("USDWrite", 450, 300)
    probe.getParam("exportMode").setValue(1)  # flattened

    def read_stage(source, name):
        """Flattens source at FRAME to a fresh .usda and opens it with pxr."""
        path = os.path.join(work_dir, "m728_%s.usda" % name)
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, FRAME, FRAME)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    time_code = Usd.TimeCode(FRAME)

    def world_of(stage, path):
        return UsdGeom.Xformable(stage.GetPrimAtPath(path)).ComputeLocalToWorldTransform(time_code)

    def local_points(stage, path):
        return [Gf.Vec3d(p) for p in UsdGeom.Mesh(stage.GetPrimAtPath(path)).GetPointsAttr().Get(time_code)]

    def world_points(stage, path):
        world = world_of(stage, path)
        return [world.Transform(p) for p in local_points(stage, path)]

    def ops(stage, path):
        xformable = UsdGeom.Xformable(stage.GetPrimAtPath(path))
        return [(op.GetOpName(), op.Get(time_code)) for op in xformable.GetOrderedXformOps()]

    def near(a, b, tolerance=1e-5):
        return all(abs(x - y) < tolerance for x, y in zip(a, b))

    def all_near(before, after):
        return len(before) == len(after) and all(near(b, a) for b, a in zip(before, after))

    def view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def drawn_bounds():
        v = view()
        value = v.property("natronSceneFramedBounds") if v is not None else None
        if not value or len(value) != 6:
            return None
        return [float(x) for x in value]

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError") and not v.property("natronSceneComposing"))

    keep = {}

    original = Usd.Stage.Open(scene_path)
    require(original is not None, "the set opens with pxr")
    chair_frame = world_of(original, "/set/chair")
    before_world = world_points(original, MESH)

    def check_hierarchy_kept(stage, label):
        for path in ("/set", "/set/chair"):
            kept = ops(stage, path) == ops(original, path)
            check(kept, "%s: %s keeps its ops (%r)" % (label, path, ops(stage, path)))

    def steps():
        require(viewer.connectInput(0, to_geo), "connect the Viewer to the USDToGeo")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        if app.timelineGetTime() != FRAME:
            keep["viewer"] = app.getViewer(viewer.getScriptName())
            require(keep["viewer"] is not None, "the Viewer has a Python handle to move the timeline")
            keep["viewer"].seek(FRAME)
            yield ("sleep", SETTLE_MS)
        report("NOTE timeline frame %r" % app.timelineGetTime())
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the chair (%r)" % (view().property("natronSceneError") if view() else None,))
        view().setProperty("natronSceneFramedBounds", None)
        QMetaObject.invokeMethod(view(), "frameScene")
        ok = yield ("until", lambda: drawn_bounds() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view publishes the bounds of the stage it draws")
        yield ("until", scene_drawn, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        shown = drawn_bounds()
        check(near(shown, COMPONENT_BOUNDS, TOLERANCE),
              "the chair is drawn at the origin in its own frame: stage bounds %r, expected %r" % (shown, COMPONENT_BOUNDS))
        world_low = [min(p[i] for p in before_world) for i in range(3)]
        check(not near(shown[:3], world_low, 1.0), "the drawn bounds are not the chair's world bounds (%r)" % (world_low,))
        shot("m728_component.png")

        translate.set(0.0, 0.0, 0.0)
        yield ("sleep", SETTLE_MS)
        stage = read_stage(to_usd, "unedited")
        require(stage is not None, "the unedited GeoToUSD flattens to a file")
        input_stage = read_stage(read, "input")
        require(input_stage is not None, "the USDRead flattens to a file")
        paths = sorted(str(p.GetPath()) for p in stage.Traverse())
        input_paths = sorted(str(p.GetPath()) for p in input_stage.Traverse())
        check(paths == input_paths, "unedited: the same prims as the input (%r, %r)" % (paths, input_paths))
        check_hierarchy_kept(stage, "unedited")
        check(all_near(local_points(input_stage, MESH), local_points(stage, MESH)),
              "unedited: the mesh keeps its points (%r)" % (local_points(stage, MESH),))
        check(all_near(before_world, world_points(stage, MESH)),
              "unedited: the mesh keeps its world points (%r)" % (world_points(stage, MESH),))
        check(stage.GetPrimAtPath(MESH).IsActive(), "unedited: the mesh is still active")

        translate.set(0.0, LIFT, 0.0)
        yield ("sleep", SETTLE_MS)
        stage = read_stage(to_usd, "edited")
        require(stage is not None, "the edited GeoToUSD flattens to a file")
        check_hierarchy_kept(stage, "edited")
        mesh = stage.GetPrimAtPath(MESH)
        check(mesh.GetTypeName() == "Mesh", "edited: %s is still a Mesh (%s)" % (MESH, mesh.GetTypeName()))
        lift = Gf.Vec3d(0.0, LIFT, 0.0)
        frame_inverse = chair_frame.GetInverse()
        expected = [chair_frame.Transform(frame_inverse.Transform(p) + lift) for p in before_world]
        after = world_points(stage, MESH)
        check(all_near(expected, after),
              "edited: the world points move by the edit through the chair's frame (%r -> %r, expected %r)"
              % (before_world, after, expected))

        message = to_usd.getPersistentMessage() or ""
        check(MESH in message and "overlaid" in message, "the node message lists %s as overlaid (%r)" % (MESH, message))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
