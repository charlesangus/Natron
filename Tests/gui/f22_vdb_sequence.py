"""GeoVDBRead reads a sequence of .vdb files, one per frame, written by VDBWrite.

Graph: GeoPrimitive (sphere) -> GeoTransform -> VDBFromPolygons -> VDBWrite renders frame 1, then,
with the GeoTransform moved MOVE_X along X, frame 2, to f22-vdb-sequence/smoke.####.vdb under
$NATRON_GUI_TEST_OUT. A GeoVDBRead on that pattern feeds a ConvertVDB (Polygons) shown in Viewer1.
The script checks:
  - VDBWrite wrote both files;
  - the GeoVDBRead's First Frame and Last Frame, and its original frame range, are 1 and 2;
  - the 3D view's geometry bounds (natronGeoBounds) at frame 2 are those of frame 1 moved MOVE_X
    along X.
Screenshots: f22_vdb_sequence_frame1.png and f22_vdb_sequence_frame2.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/f22_vdb_sequence.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
RENDER_TIMEOUT_S = 60.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
SPHERE = 3
VOXEL_SIZE = 0.1
MOVE_X = 2.0
# Both frames are meshed from the same sphere on the same voxel grid, so only the move separates them.
TOLERANCE = 0.25
FRAME_RANGE_MANUAL = 2

try:
    import NatronEngine
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import OUT, check, finish, plugin_problem, report, require, run, section, shot, viewer_up

    folder = os.path.join(OUT, "f22-vdb-sequence")
    if not os.path.isdir(folder):
        os.makedirs(folder)
    for name in os.listdir(folder):
        os.remove(os.path.join(folder, name))
    pattern = os.path.join(folder, "smoke.####.vdb")

    def make(plugin_id, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    sphere = make("GeoPrimitive", 0, 0)
    param(sphere, "type").set(SPHERE)
    transform = make("GeoTransform", 0, 120)
    require(transform.connectInput(0, sphere), "connect the sphere into the GeoTransform")
    translate = param(transform, "translate")
    from_polygons = make("VDBFromPolygons", 0, 240)
    require(from_polygons.connectInput(0, transform), "connect the GeoTransform into VDBFromPolygons")
    param(from_polygons, "voxelSize").set(VOXEL_SIZE)
    write = make("VDBWrite", 0, 360)
    require(write.connectInput(0, from_polygons), "connect VDBFromPolygons into VDBWrite")
    param(write, "filename").setValue(pattern)
    param(write, "frameRange").setValue(FRAME_RANGE_MANUAL)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(300, 600)

    keep = {}

    def view():
        for top in QApplication.topLevelWidgets():
            if not top.isVisible():
                continue
            for v in top.findChildren(QWidget, "SceneViewport"):
                if v.isVisible():
                    return v
        return None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def centre():
        bounds = prop("natronGeoBounds")
        if not bounds or len(bounds) != 6:
            return None
        return [0.5 * (float(bounds[i]) + float(bounds[i + 3])) for i in range(3)]

    def seek(frame):
        if "v" not in keep:
            keep["v"] = app.getViewer(viewer.getScriptName())
        keep["v"].seek(frame)

    def write_frame(frame):
        path = os.path.join(folder, "smoke.%04d.vdb" % frame)
        param(write, "firstFrame").setValue(frame)
        param(write, "lastFrame").setValue(frame)
        app.render(write, frame, frame)
        state = {"size": -1}

        def stable():
            if not os.path.exists(path):
                return False
            size = os.path.getsize(path)
            same = size > 0 and size == state["size"]
            state["size"] = size
            return same

        ok = yield ("until", stable, RENDER_TIMEOUT_S)
        if not ok:
            report("NOTE VDBWrite message %r, directory %r" % (write.getPersistentMessage(), sorted(os.listdir(folder))))
        require(ok, "VDBWrite wrote " + os.path.basename(path))

    def centre_at(frame):
        seek(frame)
        ok = yield ("until", lambda: prop("natronGeoFrame") == frame and centre() is not None
                    and not prop("natronSceneError"), POLL_TIMEOUT_S)
        require(ok, "the 3D view shows frame %d's geometry (%r)" % (frame, prop("natronSceneError")))
        yield ("sleep", SETTLE_MS)
        c = centre()
        report("NOTE frame %d bounds %r" % (frame, prop("natronGeoBounds")))
        shot("f22_vdb_sequence_frame%d.png" % frame)
        return c

    def steps():
        section("write the sequence")
        translate.set(0.0, 0.0, 0.0)
        yield from write_frame(1)
        translate.set(MOVE_X, 0.0, 0.0)
        yield from write_frame(2)

        section("frame range")
        read = make("GeoVDBRead", 300, 240)
        param(read, "file").setValue(pattern)
        ok = yield ("until", lambda: (read.getParam("firstFrame").getValue(), read.getParam("lastFrame").getValue()) == (1, 2),
                    POLL_TIMEOUT_S)
        check(ok, "GeoVDBRead's First Frame and Last Frame are 1 and 2 (got %r, %r)"
              % (read.getParam("firstFrame").getValue(), read.getParam("lastFrame").getValue()))
        original = param(read, "originalFrameRange")
        check((original.getValue(0), original.getValue(1)) == (1, 2),
              "GeoVDBRead's original frame range is 1 to 2 (got %r, %r)" % (original.getValue(0), original.getValue(1)))

        section("frames differ in the viewer")
        convert = make("ConvertVDB", 300, 360)
        require(convert.connectInput(0, read), "connect GeoVDBRead into ConvertVDB")
        param(convert, "convertTo").setValue(0)
        require(viewer.connectInput(0, convert), "connect the Viewer to the ConvertVDB")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: view() is not None, POLL_TIMEOUT_S)
        require(ok, "the 3D view is up")
        view().setProperty("natronGeoPublishBounds", True)
        view().update()

        # seek() does nothing when the timeline is already on the frame, so leave frame 1 first.
        yield from centre_at(2)
        first = yield from centre_at(1)
        second = yield from centre_at(2)
        report("NOTE centres: frame 1 %r, frame 2 %r" % (first, second))
        check(abs((second[0] - first[0]) - MOVE_X) < TOLERANCE,
              "frame 2's geometry is frame 1's moved %.1f along X" % MOVE_X)
        check(abs(second[1] - first[1]) < TOLERANCE and abs(second[2] - first[2]) < TOLERANCE,
              "frame 2's geometry is not moved along Y or Z")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
