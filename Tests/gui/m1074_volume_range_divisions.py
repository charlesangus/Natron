"""VolumeVisualize Compute Range fills Range from the drawn grid, and Override Divisions resamples the plane.

Graph: VDBRead on the fixture sequence Tests/fixtures/volume-sphere.####.vdb into a VolumeVisualize
(Group density, Guides Only on), shown in Viewer1. The script, at frame 1:
  - sets Range to -5 7, lets the plane draw, presses Compute Range and waits for Range to change to
    a low end at or above 0 and a high end above it, with no warning left on the node;
  - undoes, checks Range is -5 7 again, redoes and checks the computed Range is back;
  - draws Bounds to read the box around the active voxels;
  - turns Override Divisions on at 10 10 10 in Plane mode, checks Divisions is enabled only then,
    and checks the plane is flat in Z and spans the box in X and Y to within one cell.
Screenshots: m1074_volume_range_divisions_range.png and m1074_volume_range_divisions_plane.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/m1074_volume_range_divisions.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
MODE_PLANE = 0
MODE_BOUNDS = 3
AXIS_Z = 2
DIVISIONS = 10
FLAT = 1e-6

try:
    from PySide6.QtWidgets import QApplication, QWidget

    import knob_edit_common as cm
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
    param(visualize, "group").setValue("density")
    mode = param(visualize, "mode")
    mode.setValue(MODE_PLANE)
    param(visualize, "planeAxis").setValue(AXIS_Z)
    param(visualize, "planeOffset").setValue(0.5)
    value_range = param(visualize, "range")
    value_range.set(-5.0, 7.0)
    compute = param(visualize, "computeRange")
    override = param(visualize, "overrideDivisions")
    divisions = param(visualize, "divisions")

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

    def range_values():
        return (value_range.getValue(0), value_range.getValue(1))

    def drawn(shape_ok, previous):
        def ready():
            b = bounds()
            return (b is not None and b != previous and shape_ok(b)
                    and not prop("natronSceneError"))

        ok = yield ("until", ready, POLL_TIMEOUT_S)
        return ok

    def steps():
        section("viewer")
        require(viewer.connectInput(0, visualize), "connect the Viewer to VolumeVisualize")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view is up")

        section("Compute Range")
        ok = yield from drawn(lambda b: extents(b)[2] < FLAT, None)
        require(ok, "the per-voxel plane is drawn before Compute Range")
        check(not divisions.getIsEnabled(), "Divisions is disabled while Override Divisions is off")
        compute.trigger()
        ok = yield ("until", lambda: range_values() != (-5.0, 7.0), POLL_TIMEOUT_S)
        lo, hi = range_values()
        report("NOTE computed Range %r %r" % (lo, hi))
        check(ok, "Compute Range changes Range")
        check(0.0 <= lo < hi, "the density range is %r to %r, non-negative and not empty" % (lo, hi))
        yield ("sleep", SETTLE_MS)
        message = visualize.getPersistentMessage() or ""
        check(message == "", "Compute Range leaves no message on the node (got %r)" % message)
        shot("m1074_volume_range_divisions_range.png")

        section("Compute Range undo")
        require(cm.undo(), "undo Compute Range")
        ok = yield ("until", lambda: range_values() == (-5.0, 7.0), POLL_TIMEOUT_S)
        check(ok, "undoing Compute Range restores Range -5 7 (got %r)" % (range_values(),))
        redo = cm.edit_menu_action("redo")
        require(redo is not None and redo.isEnabled(), "an enabled Redo action is in the Edit menu")
        redo.trigger()
        ok = yield ("until", lambda: range_values() == (lo, hi), POLL_TIMEOUT_S)
        check(ok, "redoing Compute Range sets Range %r %r again (got %r)" % (lo, hi, range_values()))
        yield ("sleep", SETTLE_MS)
        plane = bounds()

        section("Bounds")
        mode.setValue(MODE_BOUNDS)
        ok = yield from drawn(lambda b: all(e > FLAT for e in extents(b)), plane)
        require(ok, "Bounds draws the box around the active voxels")
        box = bounds()
        report("NOTE active bounds %r" % box)

        section("Override Divisions")
        override.setValue(True)
        divisions.set(DIVISIONS, DIVISIONS, DIVISIONS)
        check(divisions.getIsEnabled(), "Divisions is enabled while Override Divisions is on")
        mode.setValue(MODE_PLANE)
        ok = yield from drawn(lambda b: extents(b)[2] < FLAT, box)
        sampled = bounds()
        report("NOTE sampled plane bounds %r, error %r" % (sampled, prop("natronSceneError")))
        check(ok, "the sampled plane is drawn flat in Z")
        if ok and sampled is not None:
            for axis, label in ((0, "X"), (1, "Y")):
                cell = (box[axis + 3] - box[axis]) / DIVISIONS
                lo_gap = abs(sampled[axis] - box[axis])
                hi_gap = abs(sampled[axis + 3] - box[axis + 3])
                check(lo_gap <= cell + 1e-6 and hi_gap <= cell + 1e-6,
                      "the sampled plane spans the active bounds in %s to within one cell (%r, %r, cell %r)"
                      % (label, lo_gap, hi_gap, cell))
            check(box[2] <= sampled[2] <= box[5], "the sampled plane lies inside the active bounds in Z")
        yield ("sleep", SETTLE_MS)
        message = visualize.getPersistentMessage() or ""
        check(message == "", "the sampled plane leaves no warning on the node (got %r)" % message)
        shot("m1074_volume_range_divisions_plane.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
