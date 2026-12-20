"""VolumeVisualize draws the VDB grids of a VDBRead as display geometry in Plane, Vectors and Bounds modes.

Graph: VDBRead on the fixture sequence Tests/fixtures/volume-sphere.####.vdb (grids density,
temperature and velocity), into a VolumeVisualize with Guides Only on, shown in Viewer1. The script
checks, from the 3D view's geometry bounds (natronGeoBounds) at frame 1:
  - Plane (Group density, Plane Axis Z) draws a flat slice: no depth along Z, wide in X and Y;
  - Vectors (Group velocity) draws lines spread through the volume;
  - Bounds (Group density) draws a box with depth along every axis, different from the vectors;
  - the node carries no warning in any of them.
Screenshots: m891_volume_visualize_plane.png, m891_volume_visualize_vectors.png and
m891_volume_visualize_bounds.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m891_volume_visualize.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
MODE_PLANE = 0
MODE_VECTORS = 2
MODE_BOUNDS = 3
AXIS_Z = 2
# The fixture sphere is 1 across, so every guide that spans it is far wider than this.
MIN_EXTENT = 0.5
FLAT = 1e-6

try:
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import FIXTURES, check, finish, plugin_problem, report, require, run, section, shot, viewer_up

    sequence = os.path.join(FIXTURES, "volume-sphere.####.vdb")
    require(os.path.isfile(os.path.join(FIXTURES, "volume-sphere.0001.vdb")), "the fixture volume-sphere.0001.vdb exists")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    read = make("VDBRead", 0, 0)
    param(read, "file").setValue(sequence)
    visualize = make("VolumeVisualize", 0, 120)
    require(visualize.connectInput(0, read), "connect the VDBRead into VolumeVisualize")
    param(visualize, "guidesOnly").setValue(True)
    group = param(visualize, "group")
    mode = param(visualize, "mode")
    param(visualize, "planeAxis").setValue(AXIS_Z)
    param(visualize, "planeOffset").setValue(0.5)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 300)

    # Wrappers of the widgets found on the way are kept alive: a child wrapper dies with its parent's.
    _held = []

    def view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            _held.append(top)
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    _held.append(v)
                    return v
        return None

    def prop(name):
        # The viewport can be rebuilt while the graph evaluates, so it is looked up on every read and
        # asked to publish its bounds each time, never once.
        try:
            v = view()
            if v is None:
                return None
            v.setProperty("natronGeoPublishBounds", True)
            return v.property(name)
        except RuntimeError:
            return None

    def bounds():
        b = prop("natronGeoBounds")
        if not b or len(b) != 6:
            return None
        return [float(x) for x in b]

    def extents(b):
        return [b[i + 3] - b[i] for i in range(3)]

    def show(label, grid, mode_index, shape_ok, previous):
        section(label)
        group.setValue(grid)
        mode.setValue(mode_index)

        def ready():
            b = bounds()
            return (b is not None and b != previous and shape_ok(extents(b))
                    and not prop("natronSceneError"))

        ok = yield ("until", ready, POLL_TIMEOUT_S)
        report("NOTE %s bounds %r, error %r" % (label, prop("natronGeoBounds"), prop("natronSceneError")))
        check(ok, "%s draws its guide geometry" % label)
        yield ("sleep", SETTLE_MS)
        message = visualize.getPersistentMessage() or ""
        check(message == "", "%s leaves no warning on the node (got %r)" % (label, message))
        shot("m891_volume_visualize_%s.png" % label.lower())
        return bounds()

    def flat_slice(e):
        return e[2] < FLAT and e[0] > MIN_EXTENT and e[1] > MIN_EXTENT

    def solid(e):
        return all(x > MIN_EXTENT for x in e)

    def steps():
        section("viewer")
        require(viewer.connectInput(0, visualize), "connect the Viewer to VolumeVisualize")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view is up")

        plane = yield from show("Plane", "density", MODE_PLANE, flat_slice, None)
        vectors = yield from show("Vectors", "velocity", MODE_VECTORS, solid, plane)
        box = yield from show("Bounds", "density", MODE_BOUNDS, solid, vectors)
        check(box is not None and vectors is not None and box != vectors,
              "Bounds and Vectors draw different geometry")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
