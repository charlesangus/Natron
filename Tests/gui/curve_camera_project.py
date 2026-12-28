"""Projecting a 3D point through an animated camera lands where the viewer shows it, at 1920x1080.

Graph: USDCamera1, whose translate and rotate are keyed so that it pans and turns over the range,
and a small USDSphere moved to POINT by a USDXformPrim, merged into a USDRender, into Tracker1, into
Viewer1. Tracker1 has one track, never tracked. A first CurveNetwork makes the curves p_x, p_y and
p_z at POINT with Constant, projects them through USDCamera1 with Project (Fit Mode left at its
default, Expand) and exports p_x and p_y In Order onto Tracker1.<track>.centerPoint. A second
CurveNetwork reads the track back with Track and exports it In Order onto Transform1.translate.

Checks, at each of FRAMES:
  - the track's center, which the viewer's track overlay is drawn at, is within PIXEL_TOL image
    pixels (plus half a screen pixel for the grab) of the centre of the sphere in the viewer, found
    as the centroid of its non-background pixels in a grab taken with no overlay drawn;
  - the round trip: Transform1.translate equals the track's center.
The track's center moves by more than MIN_TRAVEL_PX pixels over the range, so the camera's animation
is what is being followed.

Usage: Tests/gui/run-gui-test.sh Tests/gui/curve_camera_project.py <Natron binary>

Shots: curve_camera_project_first.png and curve_camera_project_last.png (the viewer at the first and
last of FRAMES with Tracker1's panel open: the track overlay sits on the rendered sphere in both,
which has moved across the frame between them).
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 480
RENDER_MS = 1500
FPS = 24.0
FIRST, LAST = 1, 10
FRAMES = (1, 3, 5, 7, 10)
POINT = (0.3, 0.2, -10.0)
RADIUS = 0.15
CAMERA_KEYS = {FIRST: ((-0.8, 0.0, 0.0), (0.0, 0.0, 0.0)), LAST: ((0.8, 0.3, 0.5), (2.0, 4.0, 0.0))}
PIXEL_TOL = 1.0
MIN_TRAVEL_PX = 50.0
# The sphere is about 40 image pixels across; three of its radii leave room for a projection that is off
# while keeping the format rectangle's edges and labels, a few hundred image pixels away, out of the search.
SEARCH_IMAGE_PX = 60
BACKGROUND = 12
ROUND_TRIP_TOL = 1e-3
MATCH_IN_ORDER = 1

try:
    from PySide6.QtCore import QMetaObject, QPoint, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtWidgets import QApplication

    import guitest as gt
    import shader_graph_util as sgu
    import curve_plot_util as cp
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # Kept for the whole run: the child wrappers die with their parent wrapper.
    _keep = {}

    def guarded(name, gen):
        try:
            yield from gen
        except Exception:
            check(False, "%s: script error: %s" % (name, traceback.format_exc()))

    class Session:
        viewer = None
        tracker = None
        track = None
        transform = None
        project = None
        exporters = ()

    S = Session()

    def centre_at(frame):
        param = S.track.getParam("centerPoint")
        return param.getValueAtTime(float(frame), 0), param.getValueAtTime(float(frame), 1)

    def translate_at(frame):
        param = S.transform.getParam("translate")
        return param.getValueAtTime(float(frame), 0), param.getValueAtTime(float(frame), 1)

    def round_trip_misses():
        out = []
        for frame in FRAMES:
            a, b = centre_at(frame), translate_at(frame)
            if abs(a[0] - b[0]) > ROUND_TRIP_TOL or abs(a[1] - b[1]) > ROUND_TRIP_TOL:
                out.append((frame, a, b))
        return out

    def visible_viewer():
        found = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
        if found:
            _keep["gl"] = found[0]
        return found[0] if found else None

    def mapping(gl):
        return [float(v) for v in gl.property("natronCanonicalToWidget")]

    def grab(widget):
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(), widget.height()).toImage()

    def banner_bottom(gl):
        """The first widget row below the viewer's persistent-message banner, 0 when none is drawn."""
        rect = gl.property("natronPersistentMessageRect")
        return rect.bottom() + 1 if rect is not None and not rect.isEmpty() else 0

    def centroid(image, around, radius, top):
        """The mean of the pixels brighter than the background within radius widget pixels of around and
        from row top down, with the topmost such row."""
        total = sx = sy = 0
        first = None
        cx, cy = int(round(around[0])), int(round(around[1]))
        for y in range(max(top, cy - radius), min(image.height(), cy + radius + 1)):
            for x in range(max(0, cx - radius), min(image.width(), cx + radius + 1)):
                if gt.pixel(image, x, y).value() > BACKGROUND:
                    total += 1
                    sx += x + 0.5
                    sy += y + 0.5
                    first = y if first is None else first
        return (sx / total, sy / total, total, first) if total else None

    def displayed(frame):
        gl = visible_viewer()
        return gl is not None and gl.property("natronDisplayedFrame") == frame

    def seek(frame):
        py_viewer = _keep.get("py_viewer")
        if py_viewer is None:
            py_viewer = app.getViewer(S.viewer.getScriptName())
            _keep["py_viewer"] = py_viewer
        py_viewer.seek(frame)

    def show_frame(frame):
        seek(frame)
        yield ("until", lambda: app.timelineGetTime() == frame and displayed(frame), cp.WAIT_S)
        yield ("sleep", RENDER_MS)

    def state_build():
        gt.section("build")
        camera = sgu.create(app, "USDCamera", 0, 0)
        sphere = sgu.create(app, "USDSphere", 200, 0)
        xform = sgu.create(app, "USDXformPrim", 200, 100)
        merge = sgu.create(app, "USDMerge", 100, 200)
        render = sgu.create(app, "USDRender", 100, 300)
        S.tracker = sgu.create(app, "Tracker", 100, 400)
        S.transform = sgu.create(app, "Transform", 400, 400)
        _keep["nodes"] = (camera, sphere, xform, merge, render, S.tracker, S.transform)
        require(camera.getScriptName() == "USDCamera1", "the camera is USDCamera1 (%s)" % camera.getScriptName())
        for frame, (translate, rotate) in sorted(CAMERA_KEYS.items()):
            for dim in range(3):
                camera.getParam("translate").setValueAtTime(translate[dim], float(frame), dim)
                camera.getParam("rotate").setValueAtTime(rotate[dim], float(frame), dim)
        sphere.getParam("radius").setValue(RADIUS)
        xform.getParam("translate").set(POINT[0], POINT[1], POINT[2])
        require(xform.connectInput(0, sphere), "the sphere goes into its USDXformPrim")
        require(merge.connectInput(0, camera), "the camera goes into the merge")
        require(merge.connectInput(1, xform), "the sphere goes into the merge")
        require(render.connectInput(0, merge), "USDRender renders the merge")
        require(S.tracker.connectInput(0, render), "Tracker1 reads the render")
        context = S.tracker.getTrackerContext()
        require(context is not None, "Tracker1 has a track context")
        S.track = context.createTrack()
        require(S.track is not None, "created a track")
        _keep["track"] = (context, S.track)
        S.viewer = app.getNode("Viewer1") or app.createNode("Viewer")
        require(S.viewer is not None, "a Viewer node exists")
        if S.viewer.getInput(0) is not None:
            S.viewer.disconnectInput(0)
        check(S.viewer.connectInput(0, S.tracker), "the Viewer shows Tracker1")

        network = sgu.create(app, "CurveNetwork", 600, 0)
        points = sgu.create(app, "curve_Constant", 0, -300, network)
        S.project = sgu.create(app, "curve_Project", 0, -200, network)
        pin = sgu.create(app, "curve_Export", 0, -100, network)
        points.getParam("rowCount").setValue(3)
        for i, axis in enumerate("xyz"):
            points.getParam("row%dName" % (i + 1)).setValue("p_" + axis)
            points.getParam("row%dValue" % (i + 1)).setValue(POINT[i])
        S.project.getParam("source").setValue(camera.getScriptName())
        check(cp.connect(points, S.project, "in"), "Project reads Constant")
        check(cp.connect(S.project, pin, "in"), "Export reads Project")
        pin.getParam("match").setValue(MATCH_IN_ORDER)
        pin.getParam("curves").setValue("p_x p_y")
        pin.getParam("targets").setValue("%s.%s.centerPoint" % (S.tracker.getScriptName(), S.track.getScriptName()))

        back = sgu.create(app, "CurveNetwork", 800, 0)
        reader = sgu.create(app, "curve_Track", 0, -200, back)
        copy = sgu.create(app, "curve_Export", 0, -100, back)
        reader.getParam("source").setValue(S.tracker.getScriptName())
        reader.getParam("tracks").setValue(S.track.getScriptName())
        check(cp.connect(reader, copy, "in"), "the second network's Export reads Track")
        copy.getParam("match").setValue(MATCH_IN_ORDER)
        copy.getParam("targets").setValue("%s.translate" % S.transform.getScriptName())
        S.exporters = (pin, copy)
        _keep["networks"] = (network, points, S.project, pin, back, reader, copy)

        start = centre_at(FIRST)
        ok = yield ("until", lambda: centre_at(FIRST) != start and not round_trip_misses(), cp.WAIT_S)
        require(ok, "the projection drives the track and comes back onto Transform1 (%r)" % (round_trip_misses(),))
        for node in (S.project, pin, reader, copy):
            check(not gt.node_error(node), "%s has no error (%r)" % (node.getScriptName(), gt.node_error(node)))
        travel = abs(centre_at(LAST)[0] - centre_at(FIRST)[0]) + abs(centre_at(LAST)[1] - centre_at(FIRST)[1])
        check(travel > MIN_TRAVEL_PX, "the projected point moves %.1f px over the range as the camera moves" % travel)

    def state_compare():
        gt.section("compare")
        ok = yield ("until", gt.viewer_up, cp.WAIT_S)
        require(ok, "the viewer is up")
        for frame in FRAMES:
            yield from show_frame(frame)
            gl = visible_viewer()
            require(gl is not None, "the viewer is visible")
            origin_x, origin_y, scale_x, scale_y = mapping(gl)
            x, y = centre_at(frame)
            at = (origin_x + x * scale_x, origin_y + y * scale_y)
            check(0 <= at[0] < gl.width() and 0 <= at[1] < gl.height(),
                  "frame %d: the projected point (%.2f, %.2f) is in the viewer" % (frame, x, y))
            # The warning banner is bright and overlays the top of the image, so it is left out of the
            # search, and a sphere touching it would be partly hidden and its centroid pulled down.
            top = banner_bottom(gl)
            radius = int(math.ceil(SEARCH_IMAGE_PX * max(abs(scale_x), abs(scale_y))))
            found = centroid(grab(gl), at, radius, top)
            require(found is not None, "frame %d: the sphere is drawn near the projected point" % frame)
            check(found[3] > top, "frame %d: the sphere is clear of the viewer's banner (top row %d, banner ends at %d)"
                  % (frame, found[3], top))
            seen = ((found[0] - origin_x) / scale_x, (found[1] - origin_y) / scale_y)
            tol = PIXEL_TOL + 0.5 / min(abs(scale_x), abs(scale_y))
            off = max(abs(seen[0] - x), abs(seen[1] - y))
            report("NOTE frame %d: projected (%.2f, %.2f), sphere centre (%.2f, %.2f) over %d pixels"
                   % (frame, x, y, seen[0], seen[1], found[2]))
            check(off <= tol, "frame %d: the projection is %.2f px from the sphere in the viewer (limit %.2f)"
                  % (frame, off, tol))

    def state_round_trip():
        gt.section("round trip")
        check(not round_trip_misses(), "at every checked frame Transform1.translate equals the track's center (%r)"
              % (round_trip_misses(),))
        yield ("sleep", 0)

    def state_shots():
        gt.section("shots")
        root = sgu.show_root_graph(app)
        require(root is not None, "the main graph is showing")
        app.selectNode(S.tracker, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(root, "showSelectedNodeSettingsPanel", Qt.DirectConnection)
        ok = yield from gt.wait_viewer_interface(S.tracker)
        require(ok, "Tracker1's viewer interface is up")
        yield from show_frame(FRAMES[0])
        gt.shot("curve_camera_project_first.png")
        yield from show_frame(FRAMES[-1])
        gt.shot("curve_camera_project_last.png")

    def steps():
        yield from cp.start(app, FIRST, LAST, FPS)
        for name, state in (("build", state_build), ("compare", state_compare), ("round trip", state_round_trip),
                            ("shots", state_shots)):
            yield from guarded(name, state())
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
