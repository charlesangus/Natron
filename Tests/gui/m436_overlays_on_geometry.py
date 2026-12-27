"""Overlays are drawn and edited on the geometry their image is projected onto.

A blue Constant feeds a Roto holding one square Bezier (its panel open), which feeds the Image input of
a USDProject3D. A USDCamera framing the card exactly is its projector, and the USDProject3D is the
material of a USDCard. A USDMerge joins the card with a second USDCamera, turned 45 degrees about the
card, into a USDRender, which renders through that first camera. The project format is 400x200, so the
card spans world x in [-1, 1] and y in [-0.5, 0.5] and plate pixel (X, Y) lands at (X/200 - 1, Y/200 -
0.5, 0).

USDRender 2D view (the viewer shows the USDRender):
  - the mapped Roto corner handles (natronSurfaceOverlayAnchors) sit within 1 px of where the turned
    camera projects the card's corners;
  - a drag from a corner moves the Roto point.
3D view (the viewer shows the USDMerge, with a second card in front of the right half of the first):
  - a handle is drawn at each corner's projection through the drawn view (natronSceneDrawnView), within
    1.5 px;
  - the right corner, hidden behind the second card, is drawn at about 30% alpha: its colour over the
    second card's, against the visible handle's colour;
  - a drag from the left corner moves the Roto point.

Run in the natron-dev container through the GL runner:
    build/m63-gui/run-gl-tests.sh Tests/gui/m436_overlays_on_geometry.py
or Tests/gui/run-gui-test.sh with GUI_TEST_TIMEOUT=420. Screenshots: m436_render_before.png,
m436_render_after.png, m436_scene_before.png and m436_scene_after.png.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 120.0
WATCHDOG_S = 400
SETTLE_MS = 700
FORMAT = (400.0, 200.0)
FOCAL = 50.0
APERTURE = (36.0, 18.0)
PROJECTOR_DISTANCE = 50.0 / 18.0
RENDER_DISTANCE = 4.0
RENDER_ANGLE = math.pi / 4.0
# Plate pixels: the square's corners, counter-clockwise from the bottom left.
SQUARE = ((100.0, 50.0), (300.0, 50.0), (300.0, 150.0), (100.0, 150.0))
LEFT_CORNER = 3
RIGHT_CORNER = 2
OCCLUDER_TRANSLATE = (0.9, 0.0, 0.5)
ANCHOR_TOL_PX = 1.0
HANDLE_TOL_PX = 1.5
DRAG_PX = (18.0, -14.0)
DRAG_STEPS = 6
FAINT_ALPHA = 0.3
FAINT_TOL = 0.15
BACKGROUND_OFFSET_PX = 14
MIN_CONTRAST = 40
# The overlay's default handle square (OverlayDrawList::kDefaultHandleSize), in device pixels.
HANDLE_SIZE_PX = 7
HANDLE_SAMPLE_HALF_PX = HANDLE_SIZE_PX // 2 - 1

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest as gt
    from guitest import check, report

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    # A child widget's wrapper dies with its parent's, so the widgets used are held here.
    held = {}

    def main_window():
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and w.isVisible():
                return w
        return None

    def activate():
        win = main_window()
        if win is not None:
            win.activateWindow()
            win.raise_()
            QApplication.processEvents()

    def create(plugin_id, x, y, panel=False):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(panel)}
        node = app.createNode(plugin_id, -1, None, props)
        gt.require(node is not None, "create %s" % plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        gt.require(p is not None, "%s has a parameter %s" % (node.getScriptName(), name))
        return p

    def connect(node, index, source):
        gt.require(node.connectInput(index, source), "%s input %d reads %s" % (node.getScriptName(), index, source.getScriptName()))

    def show(node):
        viewer = held["viewer"]
        if viewer.getInput(0) is not None:
            viewer.disconnectInput(0)
        gt.require(viewer.connectInput(0, node), "the viewer shows %s" % node.getScriptName())
        QApplication.processEvents()

    def camera(x, z, y_rotation):
        node = create("USDCamera", 300, 0)
        param(node, "focalLength").set(FOCAL)
        param(node, "horizontalAperture").set(APERTURE[0])
        param(node, "verticalAperture").set(APERTURE[1])
        param(node, "translate").set(x, 0.0, z)
        param(node, "rotate").set(0.0, y_rotation, 0.0)
        return node

    def visible_widget(class_name):
        for w in gt.widgets_of(class_name):
            try:
                if w.isVisible():
                    held.setdefault("widgets", []).append(w)
                    return w
            except RuntimeError:
                continue
        return None

    def mouse(widget, kind, wx, wy, button, buttons):
        QApplication.sendEvent(widget, QMouseEvent(kind, QPointF(wx, wy), widget.mapToGlobal(QPointF(wx, wy)), button, buttons, Qt.NoModifier))
        QApplication.processEvents()

    def key(widget, k):
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, k, Qt.NoModifier))
        QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyRelease, k, Qt.NoModifier))
        QApplication.processEvents()

    def drag(widget, start, delta):
        activate()
        mouse(widget, QEvent.MouseButtonPress, start[0], start[1], Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(widget, QEvent.MouseMove, start[0] + delta[0] * i / DRAG_STEPS, start[1] + delta[1] * i / DRAG_STEPS,
                  Qt.NoButton, Qt.LeftButton)
        mouse(widget, QEvent.MouseButtonRelease, start[0] + delta[0], start[1] + delta[1], Qt.LeftButton, Qt.NoButton)

    def grab(widget):
        QApplication.processEvents()
        origin = widget.mapToGlobal(QPoint(0, 0))
        return QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), widget.width(), widget.height()).toImage()

    # ---- geometry ----------------------------------------------------------------------------

    def on_card(corner):
        # The 2x1 card covers the plate, so one world unit spans half its width on both axes.
        units = 2.0 / FORMAT[0]
        return (corner[0] * units - 1.0, corner[1] * units - 0.5, 0.0)

    def rendered(corner):
        """Where the turned render camera puts a plate corner, in render-format pixels."""
        w = on_card(corner)
        cx, cz = RENDER_DISTANCE * math.sin(RENDER_ANGLE), RENDER_DISTANCE * math.cos(RENDER_ANGLE)
        ox, oy, oz = w[0] - cx, w[1], w[2] - cz
        x = ox * math.cos(RENDER_ANGLE) - oz * math.sin(RENDER_ANGLE)
        z = ox * math.sin(RENDER_ANGLE) + oz * math.cos(RENDER_ANGLE)
        return ((0.5 + FOCAL * x / -z / APERTURE[0]) * FORMAT[0], (0.5 + FOCAL * oy / -z / APERTURE[1]) * FORMAT[1])

    def in_scene_view(view, corner):
        """Where the 3D view's drawn view puts a plate corner on the card, in widget pixels."""
        drawn = [float(v) for v in (view.property("natronSceneDrawnView") or [])]
        if len(drawn) != 19:
            return None
        m, width, height, dpr = drawn[:16], drawn[16], drawn[17], drawn[18]
        p = on_card(corner) + (1.0,)
        clip = [sum(p[r] * m[r * 4 + c] for r in range(4)) for c in range(4)]
        if clip[3] <= 0.0:
            return None
        return ((clip[0] / clip[3] + 1.0) * 0.5 * width / dpr, (1.0 - clip[1] / clip[3]) * 0.5 * height / dpr)

    def nearest(points, target):
        best = None
        for p in points:
            d = math.hypot(p[0] - target[0], p[1] - target[1])
            if best is None or d < best[0]:
                best = (d, p)
        return best

    def point_moved(shape, index, before, t):
        after = shape.getControlPointPosition(index, t)
        return math.hypot(after[0] - before[0], after[1] - before[1]), after

    # ---- cases -------------------------------------------------------------------------------

    def render_view_case(graph):
        gt.section("render view")
        show(graph["render"])
        gl = visible_widget("ViewerGL")
        gt.require(gl is not None, "the 2D viewer shows the USDRender")
        # A new Roto starts in its Bezier tool, where a press adds a curve instead of moving a point.
        activate()
        key(gl, Qt.Key_Escape)
        key(gl, Qt.Key_Q)

        def anchors():
            return [(float(a[0]), float(a[1])) for a in (gl.property("natronSurfaceOverlayAnchors") or [])]

        ok = yield ("until", lambda: len(anchors()) >= len(SQUARE), POLL_TIMEOUT_S)
        gt.require(ok, "the Roto overlay is mapped onto the rendered card (%d anchors)" % len(anchors()))
        yield ("sleep", SETTLE_MS)
        gt.shot("m436_render_before.png")
        for i, corner in enumerate(SQUARE):
            expected = rendered(corner)
            found = nearest(anchors(), expected)
            check(found is not None and found[0] <= ANCHOR_TOL_PX,
                  "render view: corner %d is drawn at %r, the turned camera puts it at (%.2f, %.2f) (within %g px)"
                  % (i, found[1] if found else None, expected[0], expected[1], ANCHOR_TOL_PX))

        value = gl.property("natronCanonicalToWidget")
        gt.require(value is not None and len(value) == 4, "the viewer publishes natronCanonicalToWidget")
        ox, oy, sx, sy = (float(v) for v in value)
        expected = rendered(SQUARE[LEFT_CORNER])
        start = (ox + sx * expected[0], oy + sy * expected[1])
        t = app.timelineGetTime()
        before = graph["shape"].getControlPointPosition(LEFT_CORNER, t)
        drag(gl, start, DRAG_PX)
        yield ("sleep", SETTLE_MS)
        moved, after = point_moved(graph["shape"], LEFT_CORNER, before, t)
        report("NOTE render view: the Roto point moved from (%.2f, %.2f) to (%.2f, %.2f)" % (before[0], before[1], after[0], after[1]))
        check(moved > 0.5, "render view: a drag from the corner moved the Roto point (by %.2f px)" % moved)
        yield ("sleep", SETTLE_MS)
        gt.shot("m436_render_after.png")

    def scene_view_case(graph):
        gt.section("scene view")
        occluder = create("USDCard", 500, 200)
        param(occluder, "translate").set(*OCCLUDER_TRANSLATE)
        connect(graph["merge"], 2, occluder)
        show(graph["merge"])

        def view():
            return visible_widget("SceneViewport")

        def handles():
            v = view()
            return [(float(h[0]), float(h[1])) for h in ((v.property("natronSceneOverlayHandles") or []) if v else [])]

        def ready():
            v = view()
            return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                    and not v.property("natronSceneError") and len(handles()) >= len(SQUARE))

        ok = yield ("until", ready, POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view shows the scene with the Roto handles on the card (%d handles)" % len(handles()))
        yield ("sleep", SETTLE_MS)
        v = view()
        gt.shot("m436_scene_before.png")
        # The render view's drag moved a corner, so the corners are read back from the shape.
        t = app.timelineGetTime()
        corners = [tuple(graph["shape"].getControlPointPosition(i, t)[:2]) for i in range(len(SQUARE))]
        places = []
        for i, corner in enumerate(corners):
            expected = in_scene_view(v, corner)
            gt.require(expected is not None, "the 3D view publishes its drawn view and corner %d is in front of it" % i)
            found = nearest(handles(), expected)
            check(found is not None and found[0] <= HANDLE_TOL_PX,
                  "scene view: a handle of corner %d is at %r, the drawn view puts it at (%.2f, %.2f) (within %g px)"
                  % (i, found[1] if found else None, expected[0], expected[1], HANDLE_TOL_PX))
            places.append(expected)

        image = grab(v)
        dpr = v.devicePixelRatioF()

        def colour(p, dx=0):
            c = image.pixelColor(int(round((p[0] + dx) * dpr)), int(round(p[1] * dpr)))
            return (c.red(), c.green(), c.blue())

        def handle_colour(p):
            # The curve's edges meet at the corner and cross the handle's centre, so the centre pixel mixes
            # handle and line colours. The most common colour inside the handle square is the handle's own.
            cx, cy = int(round(p[0] * dpr)), int(round(p[1] * dpr))
            counts = {}
            for y in range(cy - HANDLE_SAMPLE_HALF_PX, cy + HANDLE_SAMPLE_HALF_PX + 1):
                for x in range(cx - HANDLE_SAMPLE_HALF_PX, cx + HANDLE_SAMPLE_HALF_PX + 1):
                    c = image.pixelColor(x, y)
                    key = (c.red(), c.green(), c.blue())
                    counts[key] = counts.get(key, 0) + 1
            return max(counts, key=lambda k: counts[k])

        visible, hidden = places[LEFT_CORNER], places[RIGHT_CORNER]
        handle = handle_colour(visible)
        under = colour(hidden, BACKGROUND_OFFSET_PX)
        drawn = handle_colour(hidden)
        channel = max(range(3), key=lambda c: abs(handle[c] - under[c]))
        contrast = handle[channel] - under[channel]
        report("NOTE scene view: visible handle %r, hidden handle %r over %r" % (handle, drawn, under))
        check(abs(contrast) >= MIN_CONTRAST, "scene view: the handle colour stands out from the second card (%d)" % contrast)
        if abs(contrast) >= MIN_CONTRAST:
            alpha = float(drawn[channel] - under[channel]) / contrast
            check(abs(alpha - FAINT_ALPHA) <= FAINT_TOL,
                  "scene view: the corner behind the second card is drawn at %.2f alpha (%.2f +- %.2f)" % (alpha, FAINT_ALPHA, FAINT_TOL))

        before = graph["shape"].getControlPointPosition(LEFT_CORNER, t)
        drag(v, visible, DRAG_PX)
        yield ("sleep", SETTLE_MS)
        moved, after = point_moved(graph["shape"], LEFT_CORNER, before, t)
        report("NOTE scene view: the Roto point moved from (%.2f, %.2f) to (%.2f, %.2f)" % (before[0], before[1], after[0], after[1]))
        check(moved > 0.5, "scene view: a drag from the corner handle moved the Roto point (by %.2f px)" % moved)
        gt.shot("m436_scene_after.png")

    # ---- driver ------------------------------------------------------------------------------

    def build():
        app.addFormat("m436Plate %dx%d" % FORMAT)
        project_format = app.getProjectParam("outputFormat")
        options = list(project_format.getOptions())
        project_format.setValue(next((i for i, o in enumerate(options) if "m436Plate" in str(o)), len(options) - 1))

        plate = create("Constant", 0, 0)
        param(plate, "color").set(0.0, 0.0, 1.0, 1.0)
        roto = create("Roto", 0, 100, panel=True)
        connect(roto, 0, plate)
        ctx = roto.getRotoContext()
        gt.require(ctx is not None, "the Roto node has a roto context")
        t = app.timelineGetTime()
        shape = ctx.createBezier(SQUARE[0][0], SQUARE[0][1], t)
        gt.require(shape is not None, "createBezier made a curve")
        for p in SQUARE[1:]:
            shape.addControlPoint(p[0], p[1])
        shape.setCurveFinished(True)

        projector = camera(0.0, PROJECTOR_DISTANCE, 0.0)
        project = create("USDProject3D", 0, 200)
        connect(project, 0, roto)
        connect(project, 1, projector)
        card = create("USDCard", 0, 300)
        connect(card, 0, project)
        render_camera = camera(RENDER_DISTANCE * math.sin(RENDER_ANGLE), RENDER_DISTANCE * math.cos(RENDER_ANGLE),
                               math.degrees(RENDER_ANGLE))
        merge = create("USDMerge", 0, 400)
        connect(merge, 0, card)
        connect(merge, 1, render_camera)
        render = create("USDRender", 0, 500)
        connect(render, 0, merge)
        return {"roto": roto, "shape": shape, "merge": merge, "render": render}

    def steps():
        ok = yield ("until", lambda: main_window() is not None, STARTUP_TIMEOUT_S)
        gt.require(ok, "the main window is up")
        gt.close_all_panels()
        gt.section("setup")
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        gt.require(viewer is not None, "the project has a viewer", gt.plugin_problem("Viewer"))
        held["viewer"] = viewer
        graph = build()
        held["graph"] = graph
        yield from render_view_case(graph)
        yield from scene_view_case(graph)
        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
