"""The 3D view's geometry marker controls: marker sizes, label size, every marker of the display
bar, per-marker visibility (always, selected only, near the pointer) and the Display Options popup.

Graph: GeoPrimitive (sphere) -> Viewer1, then GeoPrimitive (grid of about a million points) ->
Viewer1.

Checks:
  - the point markers are drawn MARKER_PIXELS wide on screen (natronGeoMarkerPixels);
  - Point Size 3 draws the point markers three times as wide without re-collecting their points
    (natronGeoGuides keeps the guide's points version);
  - Label Size changes the painted labels' height (natronGeoLabelHeight);
  - each marker adds its guide prim (natronGeoGuides) or paints its labels (natronGeoLabelKinds);
  - point numbers shown on Selected Only number only the points selected in Points mode;
  - with Use Displayed Settings off for Selected and its Point Size at 2, picking points draws
    their vertex markers in a second guide (VertexMarkersSelected) twice as wide;
  - point numbers shown Near Pointer are painted only within the pointer's reach, and none once
    the pointer leaves the view;
  - stepping Point Size on a million-point grid serves each step promptly;
  - the Display Options popup shows the category, sizes and visibility controls.

Mouse and key events are sent to the SceneViewport. Run through Tests/gui/run-gui-test.sh.
Screenshots and results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status
0 only if every check passed.
"""
import math
import os
import re
import sys
import time
import traceback

import shiboken6

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICK_TIMEOUT_S = 3.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
NEAR_POINTER_RADIUS = 60.
# A step of Point Size on the million-point grid must be drawn within this long.
HEAVY_STEP_S = 5.0
# Wheel steps that move the camera in to the grid, each to 0.85 of its distance: most of the million points
# fall outside the view, so a step is not dominated by a software draw of overlapping markers.
HEAVY_DOLLY_STEPS = 20
GRID_SEGMENTS = 999
# The point markers' diameter in logical pixels at Point Size 1, and how far off it may be read.
MARKER_PIXELS = 4.
MARKER_PIXELS_TOLERANCE = 0.5
VISIBILITY_ALWAYS, VISIBILITY_SELECTED, VISIBILITY_NEAR = 0, 1, 2
# Per marker toggle: the guide prim it adds, or None for the label kind of the same name.
MARKERS = (("pointMarkers", "PointMarkers"), ("pointNumbers", None), ("normals", "Normals"),
           ("pointUVs", None), ("pointPositions", None), ("vertexMarkers", "VertexMarkers"),
           ("vertexNumbers", None), ("primitiveNumbers", None), ("primitiveNormals", "PrimitiveNormals"),
           ("hulls", "Hulls"), ("tintBackfaces", "BackfaceTint"))

try:
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent, QWheelEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMenu, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

    sphere = app.createNode("GeoPrimitive")
    require(sphere is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    sphere.getParam("type").setValue(3)
    grid = app.createNode("GeoPrimitive")
    require(grid is not None, "create a second GeoPrimitive")
    grid.getParam("type").setValue(1)
    grid.getParam("gridRows").setValue(GRID_SEGMENTS)
    grid.getParam("gridColumns").setValue(GRID_SEGMENTS)

    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    sphere.setPosition(0, 0)
    grid.setPosition(200, 0)
    viewer.setPosition(0, 200)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def guide(name):
        """The [count, width, version] of a guide prim, or None while it is not authored."""
        entry = prop("natronGeoGuides", {}).get(name)
        return list(entry) if entry else None

    def label_kinds():
        return dict(prop("natronGeoLabelKinds", {}))

    def labels(kind):
        return [list(entry) for entry in prop("natronGeoLabelList", []) if entry[0] == kind]

    bar_wrappers = []

    def row():
        rows = [w for w in QApplication.allWidgets() if w.objectName() == "sceneDisplayBar"]
        if not rows:
            return None
        # Child wrappers die with their parent wrapper, so the bar's wrapper is kept for the whole run.
        bar_wrappers[:] = [rows[0]]
        return rows[0]

    def control(name):
        r = row()
        if r is None:
            return None
        found = [w for w in r.findChildren(QWidget) if w.objectName() == name]
        return found[0] if found else None

    def control_value(name):
        w = control(name)
        return w.value() if w is not None and shiboken6.isValid(w) else None

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def set_knob(name, value):
        viewer.getParam(name).setValue(value)

    def markers_off():
        for name, _ in MARKERS:
            set_knob(name, False)
            set_knob(name + "Visibility", VISIBILITY_ALWAYS)

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.NoModifier))

    def drag(start, end, steps=8):
        v = view()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def hover(pos):
        v = view()
        mouse(v, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    def point_numbers(text):
        """The point numbers of a points pattern ("3 5", "0-6", "0-6:2")."""
        numbers = set()
        for token in text.split():
            m = re.match(r"^(\d+)(?:-(\d+)(?::(\d+))?)?$", token)
            if m is None:
                continue
            first = int(m.group(1))
            last = int(m.group(2)) if m.group(2) else first
            numbers.update(range(first, last + 1, int(m.group(3)) if m.group(3) else 1))
        return numbers

    def marker_pixels_are(size):
        """Whether the point markers are drawn at Point Size size for the view as it stands: their
        widths follow the view a sync after it moves, so a width read before that is not the base."""
        pixels = prop("natronGeoMarkerPixels")
        return pixels is not None and abs(pixels - MARKER_PIXELS * size) <= MARKER_PIXELS_TOLERANCE

    def width_scaled(base, factor):
        g = guide("PointMarkers")
        return g is not None and abs(g[1] - base * factor) <= 1e-4 * max(1., abs(base * factor))

    def dolly(steps):
        """Wheels the viewport in (steps > 0) or out (steps < 0) about its centre."""
        v = view()
        pos = QPointF(v.width() / 2.0, v.height() / 2.0)
        for _ in range(abs(steps)):
            QApplication.sendEvent(v, QWheelEvent(pos, QPointF(v.mapToGlobal(pos.toPoint())), QPoint(0, 0),
                                                  QPoint(0, 120 if steps > 0 else -120), Qt.NoButton, Qt.NoModifier,
                                                  Qt.NoScrollPhase, False))
        QApplication.processEvents()

    def steps():
        require(viewer.connectInput(0, sphere), "connect the Viewer to the sphere")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the sphere (%r)" % (prop("natronSceneError"),))
        view().setProperty("natronGeoPublishLabels", True)
        markers_off()
        yield settle()

        # Sizes.
        set_knob("pointMarkers", True)
        ok = yield ("until", lambda: guide("PointMarkers") is not None, POLL_TIMEOUT_S)
        require(ok, "Point Markers authors the PointMarkers guide")
        ok = yield ("until", lambda: marker_pixels_are(1.), POLL_TIMEOUT_S)
        check(ok, "the point markers are %g pixels wide (%r)" % (MARKER_PIXELS, prop("natronGeoMarkerPixels")))
        count, width, version = guide("PointMarkers")
        set_knob("pointSize", 3.)
        ok = yield ("until", lambda: width_scaled(width, 3.), POLL_TIMEOUT_S)
        check(ok, "Point Size 3 triples the point markers' width (%r from %r)" % (guide("PointMarkers"), width))
        check(guide("PointMarkers")[2] == version and guide("PointMarkers")[0] == count,
              "resizing the point markers keeps their points (%r, was %r)" % (guide("PointMarkers"), [count, width, version]))
        check(control_value("pointSize") is not None and abs(control_value("pointSize") - 3.) < 1e-9,
              "the Point Size field follows its knob")
        shot("m607-point-size-3.png")
        set_knob("pointSize", 1.)
        set_knob("pointMarkers", False)

        set_knob("pointNumbers", True)
        ok = yield ("until", lambda: label_kinds().get("pointNumbers", 0) > 0, POLL_TIMEOUT_S)
        check(ok, "Point Numbers paints labels")
        height = int(prop("natronGeoLabelHeight", 0))
        set_knob("labelSize", 24)
        ok = yield ("until", lambda: int(prop("natronGeoLabelHeight", 0)) > height, POLL_TIMEOUT_S)
        check(ok, "Label Size 24 raises the labels' height (%r from %d)" % (prop("natronGeoLabelHeight"), height))
        shot("m607-label-size-24.png")
        set_knob("labelSize", 12)
        set_knob("pointNumbers", False)
        yield settle()

        # Every marker.
        for name, prim in MARKERS:
            set_knob(name, True)
            if prim is None:
                ok = yield ("until", lambda: label_kinds().get(name, 0) > 0, POLL_TIMEOUT_S)
                check(ok, "%s paints its labels (%r)" % (name, label_kinds()))
            else:
                ok = yield ("until", lambda: guide(prim) is not None and guide(prim)[0] > 0, POLL_TIMEOUT_S)
                check(ok, "%s authors the %s guide (%r)" % (name, prim, guide(prim)))
            yield settle()
            shot("m607-marker-%s.png" % name)
            set_knob(name, False)
            if prim is None:
                ok = yield ("until", lambda: label_kinds().get(name, 0) == 0, POLL_TIMEOUT_S)
            else:
                ok = yield ("until", lambda: guide(prim) is None or guide(prim)[0] == 0, POLL_TIMEOUT_S)
            check(ok, "turning %s off removes it" % name)

        # Selected Only.
        key(Qt.Key_F9)
        ok = yield ("until", lambda: prop("natronGeoPickMode") == "points", PICK_TIMEOUT_S)
        require(ok, "Points mode is on (%r)" % (prop("natronGeoPickMode"),))
        v = view()
        centre = v.rect().center()
        quarter = QPoint(v.width() // 8, v.height() // 8)
        before = str(prop("natronGeoSelection", ""))
        drag(centre - quarter, centre + quarter)
        ok = yield ("until", lambda: str(prop("natronGeoSelection", "")) != before, PICK_TIMEOUT_S)
        selected = point_numbers(str(prop("natronGeoSelection", "")))
        require(ok and bool(selected), "a marquee selects some of the sphere's points (%r)" % (prop("natronGeoSelection"),))
        set_knob("pointNumbersVisibility", VISIBILITY_SELECTED)
        set_knob("pointNumbers", True)
        ok = yield ("until", lambda: len(labels("pointNumbers")) > 0, POLL_TIMEOUT_S)
        numbered = set(int(entry[1]) for entry in labels("pointNumbers"))
        check(ok, "Selected Only point numbers paints labels")
        check(bool(numbered) and numbered <= selected,
              "Selected Only numbers only selected points (%d numbered, %d selected, %d others)"
              % (len(numbered), len(selected), len(numbered - selected)))
        shot("m607-selected-only.png")
        set_knob("pointNumbers", False)

        # The Selected category's own size.
        set_knob("vertexMarkers", True)
        set_knob("vertexMarkersSelected", True)
        set_knob("useDisplayedSettingsSelected", False)
        set_knob("pointSizeSelected", 2.)
        ok = yield ("until", lambda: guide("VertexMarkers") is not None, POLL_TIMEOUT_S)
        require(ok, "Vertex Markers authors the VertexMarkers guide")
        before = str(prop("natronGeoSelection", ""))
        eighth = QPoint(v.width() // 16, v.height() // 16)
        drag(centre - eighth, centre + eighth)
        ok = yield ("until", lambda: str(prop("natronGeoSelection", "")) != before, PICK_TIMEOUT_S)
        require(ok and bool(point_numbers(str(prop("natronGeoSelection", "")))),
                "a smaller marquee picks other points (%r)" % (prop("natronGeoSelection"),))

        def split():
            rest, picked = guide("VertexMarkers"), guide("VertexMarkersSelected")
            return (rest is not None and picked is not None and rest[0] > 0 and picked[0] > 0
                    and abs(picked[1] - rest[1] * 2.) <= 1e-4 * max(1., rest[1] * 2.))

        ok = yield ("until", split, POLL_TIMEOUT_S)
        check(ok, "a Selected Point Size of 2 draws the picked points' vertex markers in a second guide twice as wide "
              "(%r, %r)" % (guide("VertexMarkersSelected"), guide("VertexMarkers")))
        shot("m607-selected-category-size.png")
        set_knob("vertexMarkers", False)
        set_knob("vertexMarkersSelected", False)
        set_knob("pointSizeSelected", 1.)
        set_knob("useDisplayedSettingsSelected", True)
        key(Qt.Key_F9)
        ok = yield ("until", lambda: guide("VertexMarkers") is None and guide("VertexMarkersSelected") is None,
                    POLL_TIMEOUT_S)
        check(ok, "turning the vertex markers off removes both their guides")

        # Near Pointer.
        set_knob("pointNumbersVisibility", VISIBILITY_NEAR)
        set_knob("pointNumbers", True)
        v = view()
        pointer = v.rect().center()
        hover(pointer)
        ok = yield ("until", lambda: len(labels("pointNumbers")) > 0, POLL_TIMEOUT_S)
        near = labels("pointNumbers")
        far = [e for e in near if math.hypot(e[2] - pointer.x(), e[3] - pointer.y()) > NEAR_POINTER_RADIUS + 1.]
        check(ok, "Near Pointer point numbers paints labels by the pointer (%d)" % len(near))
        check(not far, "Near Pointer paints no label beyond the pointer's reach (%d of %d)" % (len(far), len(near)))
        shot("m607-near-pointer.png")
        QApplication.sendEvent(v, QEvent(QEvent.Leave))
        QApplication.processEvents()
        v.update()
        ok = yield ("until", lambda: len(labels("pointNumbers")) == 0, POLL_TIMEOUT_S)
        check(ok, "Near Pointer paints no label once the pointer leaves the view")
        set_knob("pointNumbers", False)
        set_knob("pointNumbersVisibility", VISIBILITY_ALWAYS)

        # The Display Options popup.
        button = control("sceneDisplayOptions")
        menu = [m for m in QApplication.allWidgets() if isinstance(m, QMenu) and m.objectName() == "sceneDisplayOptionsMenu"]
        if check(button is not None and bool(menu), "the display bar has the Display Options popup"):
            for name in ("markerCategory", "useDisplayedSettings", "pointSize", "lineSize", "normalScale", "vectorScale",
                         "labelSize", "pointNumbersVisibility", "hullsVisibility"):
                check(control(name) is not None, "the Display Options popup has a %s control" % name)
            menu[0].popup(button.mapToGlobal(QPoint(0, button.height())))
            yield settle()
            shot("m607-display-options.png")
            menu[0].hide()
            yield settle()

        # A million points.
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, grid), "connect the Viewer to the grid")
        set_knob("pointMarkers", True)
        ok = yield ("until", lambda: scene_drawn() and guide("PointMarkers") is not None
                    and guide("PointMarkers")[0] >= (GRID_SEGMENTS + 1) ** 2, 4 * POLL_TIMEOUT_S)
        require(ok, "the grid's point markers are authored (%r)" % (guide("PointMarkers"),))
        ok = yield ("until", lambda: marker_pixels_are(1.), POLL_TIMEOUT_S)
        check(ok, "the grid's point markers are %g pixels wide (%r)" % (MARKER_PIXELS, prop("natronGeoMarkerPixels")))
        dolly(HEAVY_DOLLY_STEPS)
        yield settle()
        ok = yield ("until", lambda: marker_pixels_are(1.), POLL_TIMEOUT_S)
        check(ok, "the grid's point markers are still %g pixels wide close up (%r)" % (MARKER_PIXELS, prop("natronGeoMarkerPixels")))
        check(guide("PointMarkers")[0] >= (GRID_SEGMENTS + 1) ** 2,
              "the grid's guide still holds every point close up (%r)" % (guide("PointMarkers"),))
        base = guide("PointMarkers")[1]
        slowest = 0.
        for size in (1.5, 2., 2.5, 3., 3.5, 4.):
            start = time.monotonic()
            set_knob("pointSize", size)
            ok = yield ("until", lambda: width_scaled(base, size), POLL_TIMEOUT_S)
            elapsed = time.monotonic() - start
            slowest = max(slowest, elapsed)
            check(ok, "Point Size %g is drawn on the grid (%.2f s)" % (size, elapsed))
        report("NOTE slowest Point Size step on %d points: %.2f s" % ((GRID_SEGMENTS + 1) ** 2, slowest))
        check(slowest <= HEAVY_STEP_S, "each Point Size step on the grid is drawn within %g s (%.2f s)" % (HEAVY_STEP_S, slowest))
        shot("m607-grid-point-size.png")
        set_knob("pointSize", 1.)
        dolly(-HEAVY_DOLLY_STEPS)
        yield settle()
        markers_off()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
