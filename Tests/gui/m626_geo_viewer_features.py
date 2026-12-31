"""Every 3D viewer feature on native geometry, drawn from the scene index.

Graph: GeoPrimitive Cube (cube) -> GeoTransform Xform -> GeoScatter Scatter, Viewer1 on Xform for
every section but the last, on Scatter for the delegate switch. Each section checks what is drawn
(the view's pixels against a frame taken before the change) as well as the state the view
publishes.

Sections:
  - Native path: once the view first shows the cube, its scene index has added prims
    (natronGeoIndexAdded > 0), so every later section runs on the native path, not a staged layer;
  - Framing: A frames natronGeoBounds of the translated cube, F the selected cube where it moved to;
  - Prim pick and selection tint: in Objects mode a click on the cube selects it and the cube's
    pixels change; a click on empty space clears it and the pixels return;
  - Display highlight: the pointer resting on the cube publishes its path (natronSceneHover) and
    draws it highlighted, and leaving the view clears both;
  - Marquee pick: a marquee over the view selects the cube in Objects mode, then points, edges and
    primitives in their pick modes, each drawn;
  - Component pick: a click on a corner, the middle of a side and the face selects one point, one
    edge (drawn as the SelectedEdges guide) and one primitive, each drawn;
  - GeoDisplay guides: Point Markers authors the PointMarkers guide, Point Size resizes it, and its
    pixels are drawn;
  - Prim handles: Xform's translate arrows are drawn, a drag of one moves Xform along X, and the
    arrows' pixels go with the Select tool;
  - Delegate switch: the scattered points are drawn on Storm, on Cycles and on Storm again.

Skips the Cycles part (exit 0 on the rest) when the Renderer submenu has no available Cycles entry.
Mouse and key events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import math
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
PICK_TIMEOUT_S = 5.0
REFINE_TIMEOUT_S = 180.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
DEFAULT_NAVIGATION_PRESET = 0
MAYA_PRESET = 1
OWNER = 0
CUBE = 2
COUNT = 300
PSCALE = 0.12
TOL = 1e-3
DIFFERENCE = 10
MIN_CHANGED = 40
MIN_MARKER_PIXELS = 4
MIN_DRAWN = 200
HUD_MARGIN = 28
CORNER_INSET = 12
STORM_ID = "HdStormRendererPlugin"
CYCLES_ID = "HdCyclesPlugin"
MAX_SAMPLES = 4
TRANSLATE_X = 0
MODES = ("objects", "points", "edges", "primitives")

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QWidget

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of
    from view_pixels_util import grab

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    transform_target = settings.getParam("viewer3DTransformTarget")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    require(transform_target is not None, "Preferences have a viewer3DTransformTarget parameter")
    original_navigation = navigation.getValue()
    original_target = transform_target.getValue()
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)
    transform_target.setValue(OWNER)
    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    cube.getParam("cubeSubdivisions").set(1, 1, 1)
    xform = make("GeoTransform", "Xform", 0, 120)
    require(xform.connectInput(0, cube), "connect Cube into Xform")
    translate = xform.getParam("translate")
    translate.set(3.0, 1.0, 0.0)
    scatter = make("GeoScatter", "Scatter", 200, 240)
    scatter.getParam("generate").setValue(0)
    scatter.getParam("totalCount").setValue(COUNT)
    scatter.getParam("relaxPoints").setValue(False)
    scatter.getParam("useOutputRadiusAttribute").setValue(True)
    scatter.getParam("scaleRadiiBy").setValue(1000.0)
    scatter.getParam("useMaxRelaxRadius").setValue(True)
    scatter.getParam("maxRelaxRadius").setValue(PSCALE)
    require(scatter.connectInput(0, xform), "connect Xform into Scatter")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 400)

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if views:
            _held.append(views[0])
            return views[0]
        return None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        return (bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not prop("natronSceneError")
                and prop("natronSceneFreeCamera") is not None)

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def control(bar_name, name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        bar = tabs[0].findChild(QWidget, bar_name)
        if bar is None:
            return None
        _held.append(bar)
        found = [w for w in bar.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def pick_tool(name, label):
        button = control("sceneToolBar", name)
        require(button is not None, "the left bar has a %s button" % label)
        button.click()
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers))

    def click(pos, modifiers=Qt.NoModifier):
        v = view()
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def marquee(start, end, steps=10):
        v = view()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def hover_at(pos):
        mouse(view(), QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()

    def leave():
        QApplication.sendEvent(view(), QEvent(QEvent.Leave))
        QApplication.processEvents()

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, Qt.NoModifier)
        QApplication.processEvents()

    def whole_view():
        v = view()
        return QPoint(3, 3), QPoint(v.width() - 4, v.height() - 4)

    def around(pos, radius=6, step=3):
        yield pos
        for r in range(step, radius + 1, step):
            for dx, dy in ((-r, r), (-r, 0), (0, r), (r, r), (r, 0), (0, -r), (-r, -r), (r, -r), (-r, r)):
                yield pos + QPoint(dx, dy)

    def pixels():
        return grab(view())

    def changed_pixels(a, b, region=None, step=2):
        """How many of the pixels sampled every step pixels, within region (x0, y0, x1, y1), differ
        between the frames by more than DIFFERENCE in any channel."""
        if a.size() != b.size():
            return a.width() * a.height()
        x0, y0, x1, y1 = region or (0, HUD_MARGIN, a.width(), a.height() - HUD_MARGIN)
        n = 0
        for y in range(max(0, y0), min(a.height(), y1), step):
            for x in range(max(0, x0), min(a.width(), x1), step):
                if a.pixel(x, y) == b.pixel(x, y):
                    continue
                p, q = a.pixelColor(x, y), b.pixelColor(x, y)
                if max(abs(p.red() - q.red()), abs(p.green() - q.green()), abs(p.blue() - q.blue())) > DIFFERENCE:
                    n += 1
        return n

    def changed_near(a, b, pos, radius=10):
        return changed_pixels(a, b, (pos.x() - radius, pos.y() - radius, pos.x() + radius + 1, pos.y() + radius + 1), step=1)

    def drawn_pixels(name):
        """The pixels of the view inside the HUD margins that differ from its top-left corner colour."""
        shot(name + ".png")
        image = pixels()
        c = image.pixelColor(CORNER_INSET, HUD_MARGIN + CORNER_INSET)
        n = 0
        for y in range(HUD_MARGIN, image.height() - HUD_MARGIN, 2):
            for x in range(0, image.width(), 2):
                p = image.pixelColor(x, y)
                if max(abs(p.red() - c.red()), abs(p.green() - c.green()), abs(p.blue() - c.blue())) > DIFFERENCE:
                    n += 1
        report("NOTE %s: %d drawn pixels" % (name, n))
        return n

    def selection():
        value = prop("natronSceneSelection")
        return [str(p) for p in value] if value else []

    def count():
        return int(prop("natronGeoSelectionCount", 0) or 0)

    def pattern():
        return str(prop("natronGeoSelection", "") or "")

    def hovered():
        return str(prop("natronSceneHover", "") or "")

    def guide(name):
        entry = (prop("natronGeoGuides", {}) or {}).get(name)
        return list(entry) if entry else None

    def guide_count(name):
        entry = guide(name)
        return int(entry[0]) if entry else 0

    def bounds():
        value = prop("natronGeoBounds")
        return [float(x) for x in value] if value and len(value) == 6 else None

    def camera():
        value = prop("natronSceneFreeCamera")
        return [float(x) for x in value] if value and len(value) == 7 else None

    def expected(b, c):
        centre = [(b[i] + b[i + 3]) * 0.5 for i in range(3)]
        radius = 0.5 * math.sqrt(sum((b[i + 3] - b[i]) ** 2 for i in range(3)))
        return centre, radius / math.sin(math.radians(c[6]) * 0.5) * 1.05

    def framed_on(b):
        c = camera()
        if b is None or c is None:
            return False
        centre, distance = expected(b, c)
        return all(abs(c[i] - centre[i]) < TOL for i in range(3)) and abs(c[3] - distance) < TOL * max(1.0, distance)

    def wait_bounds(test, what):
        v = view()
        v.update()
        ok = yield ("until", lambda: scene_drawn() and bounds() is not None and test(bounds()), POLL_TIMEOUT_S)
        require(ok, "the view shows %s (bounds %r, error %r)" % (what, prop("natronGeoBounds"), prop("natronSceneError")))
        yield settle()

    def frame(k, b, what):
        key(k)
        ok = yield ("until", lambda: framed_on(b), POLL_TIMEOUT_S)
        c = camera()
        want = expected(b, c) if b is not None and c is not None else None
        check(ok, "%s frames %s: camera %r, bounds %r, expected %r" % ("A" if k == Qt.Key_A else "F", what, c, b, want))
        yield settle()

    def set_mode(index):
        key((Qt.Key_F8, Qt.Key_F9, Qt.Key_F10, Qt.Key_F11)[index])
        return ("until", lambda: prop("natronGeoPickMode") == MODES[index], PICK_TIMEOUT_S)

    def pick_until(positions, want):
        for pos in positions:
            click(pos)
            ok = yield ("until", want, PICK_TIMEOUT_S)
            if ok:
                return pos
        return None

    def square():
        """The cube's square in the front view: its centre and half extent, from the pixels along the
        centre row and column that differ from the view's corner."""
        image = pixels()
        background = image.pixel(2, HUD_MARGIN + 2)
        cx, cy = image.width() // 2, image.height() // 2
        right = cx
        for x in range(cx, image.width() - 2):
            if image.pixel(x, cy - 3) != background:
                right = x
        top = cy
        for y in range(cy, HUD_MARGIN, -1):
            if image.pixel(cx + 3, y) != background:
                top = y
        return QPoint(cx, cy), right - cx, cy - top

    def region_of(centre, half_w, half_h):
        return (centre.x() - half_w, centre.y() - half_h, centre.x() + half_w + 1, centre.y() + half_h + 1)

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def drag_handle(handle, offset, steps=10):
        found = handles()
        if handle not in found:
            return False
        v = view()
        start = found[handle]
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, steps + 1):
            mouse(v, QEvent.MouseMove, start + offset * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, start + offset, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()
        return True

    def values(param):
        return [param.getValue(i) for i in range(param.getNumDimensions())]

    def popup():
        return QApplication.activePopupWidget()

    def post_context_menu(v, state):
        centre = v.rect().center()

        def post():
            press = QMouseEvent(QEvent.MouseButtonPress, QPointF(centre), QPointF(v.mapToGlobal(centre)),
                                Qt.RightButton, Qt.RightButton, Qt.NoModifier)
            QApplication.sendEvent(v, press)
            event = QContextMenuEvent(QContextMenuEvent.Mouse, centre, v.mapToGlobal(centre), Qt.NoModifier)
            QApplication.sendEvent(v, event)
            state["closed"] = True

        QTimer.singleShot(0, post)

    def close_menus():
        for _ in range(4):
            p = popup()
            if p is None:
                break
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()

    def pick_renderer(label_start):
        """Steps that pick the first Renderer submenu entry whose label starts with label_start;
        return False when the build has none that can render."""
        gui = main_gui()
        if gui is not None:
            gui.activateWindow()
            gui.raise_()
        QApplication.processEvents()
        state = {}
        post_context_menu(view(), state)
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        require(ok, "the view's context menu opens")
        menu = popup()
        _held.append(menu)
        found = [a for a in menu.actions() if a.text().replace("&", "") == "Renderer" and a.menu() is not None]
        require(bool(found), "the context menu has a Renderer submenu")
        action = found[0]
        _held.append(action)
        sub = action.menu()
        _held.append(sub)
        menu.setActiveAction(action)
        QTest.keyClick(menu, Qt.Key_Right)
        yield ("until", lambda: sub.isVisible(), 5.0)
        found = [a for a in sub.actions() if a.text().replace("&", "").startswith(label_start)]
        usable = bool(found) and found[0].isEnabled() and "unavailable" not in found[0].text()
        if usable:
            found[0].trigger()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return usable

    def repaint():
        t0 = time.time() * 1000.0
        v = view()
        if v is not None:
            v.update()
        ok = yield ("until", lambda: (prop("natronSceneLastPaintMs", 0) or 0) >= t0, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        return ok

    def on_storm():
        return prop("natronSceneRenderer") == STORM_ID and prop("natronSceneActiveRenderer", STORM_ID) == STORM_ID

    def clear_selection():
        click(QPoint(3, HUD_MARGIN + 3))
        ok = yield ("until", lambda: selection() == [], PICK_TIMEOUT_S)
        yield settle()
        return ok

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(viewer.connectInput(0, xform), "connect the Viewer to Xform")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        view().setProperty("natronGeoPublishBounds", True)
        yield from wait_bounds(lambda b: b[0] > 2.0, "the translated cube")
        yield settle()
        require(int(prop("natronGeoIndexAdded", 0) or 0) > 0,
                "Native path: the cube is served by the geometry scene index (%r added, layer staged %r)"
                % (prop("natronGeoIndexAdded"), prop("natronGeoLayerStaged")))
        pick_tool("sceneToolSelect", "Select")
        pick_tool("geoPickObjects", "Objects")

        section("Framing")
        yield from frame(Qt.Key_A, bounds(), "the translated cube")
        shot("m626-feat-frame-all.png")
        v = view()
        click(QPoint(v.width() // 2, v.height() // 2))
        ok = yield ("until", lambda: len(selection()) > 0, POLL_TIMEOUT_S)
        require(ok, "Framing: a click on the framed cube selects it (selection %r)" % (selection(),))
        translate.set(-2.0, 0.5, 1.0)
        yield from wait_bounds(lambda b: b[0] < -2.0, "the moved cube")
        yield from frame(Qt.Key_F, bounds(), "the selected cube where it moved to")
        shot("m626-feat-frame-selected.png")
        translate.set(0.0, 0.0, 0.0)
        yield from wait_bounds(lambda b: abs(b[0] + b[3]) < 1e-3, "the cube back at the origin")
        ok = yield from clear_selection()
        require(ok, "Framing: a click on empty space clears the selection (%r)" % (selection(),))
        key(Qt.Key_Z)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "front", PICK_TIMEOUT_S)
        require(ok, "Z puts the view in the front view (%r)" % (prop("natronSceneViewMode"),))
        key(Qt.Key_A)
        yield settle()
        centre, half_w, half_h = square()
        report("NOTE cube square centre %d,%d half %dx%d" % (centre.x(), centre.y(), half_w, half_h))
        require(10 < half_w < v.width() // 2 - 4 and 10 < half_h < v.height() // 2 - 4,
                "the cube draws as a square inside the front view (half %dx%d)" % (half_w, half_h))
        region = region_of(centre, half_w, half_h)
        corner = centre + QPoint(half_w, -half_h)
        side = centre + QPoint(half_w, 0)

        section("Prim pick and selection tint")
        leave()
        yield ("until", lambda: hovered() == "", PICK_TIMEOUT_S)
        yield settle()
        plain = pixels()
        hit = yield from pick_until(around(centre), lambda: len(selection()) > 0)
        require(hit is not None, "Prim pick: a click on the cube selects it (selection %r)" % (selection(),))
        leave()
        yield ("until", lambda: hovered() == "", PICK_TIMEOUT_S)
        yield settle()
        tinted = pixels()
        n = changed_pixels(plain, tinted, region)
        check(n >= MIN_CHANGED, "Selection tint: the picked cube's pixels change (%d changed, wanted %d, selection %r)"
              % (n, MIN_CHANGED, selection()))
        shot("m626-feat-prim-picked.png")
        ok = yield from clear_selection()
        if check(ok, "Prim pick: a click on empty space clears the selection (%r)" % (selection(),)):
            n = changed_pixels(plain, pixels(), region)
            check(n < MIN_CHANGED, "Selection tint: the cube's pixels return when deselected (%d still differ)" % n)

        section("Display highlight")
        hover_at(QPoint(3, HUD_MARGIN + 3))
        yield ("until", lambda: hovered() == "", PICK_TIMEOUT_S)
        yield settle()
        plain = pixels()
        hit = None
        for pos in around(centre):
            hover_at(pos)
            ok = yield ("until", lambda: hovered().startswith("/"), PICK_TIMEOUT_S)
            if ok:
                hit = pos
                break
        require(hit is not None, "Display highlight: the pointer on the cube publishes its path (natronSceneHover %r)" % (hovered(),))
        yield settle()
        n = changed_pixels(plain, pixels(), region)
        check(n >= MIN_CHANGED, "Display highlight: the hovered cube is drawn highlighted (%d changed, wanted %d)" % (n, MIN_CHANGED))
        shot("m626-feat-hover.png")
        leave()
        ok = yield ("until", lambda: hovered() == "", PICK_TIMEOUT_S)
        check(ok, "Display highlight: leaving the view clears the hover (%r)" % (hovered(),))
        yield settle()
        n = changed_pixels(plain, pixels(), region)
        check(n < MIN_CHANGED, "Display highlight: the highlight's pixels go with it (%d still differ)" % n)

        section("Marquee pick")
        start, end = whole_view()
        marquee(start, end)
        ok = yield ("until", lambda: len(selection()) > 0, PICK_TIMEOUT_S)
        check(ok, "Marquee pick: a marquee over the view selects the cube in Objects mode (selection %r)" % (selection(),))
        leave()
        yield settle()
        n = changed_pixels(plain, pixels(), region)
        check(n >= MIN_CHANGED, "Marquee pick: the marqueed cube is drawn selected (%d changed)" % n)
        shot("m626-feat-marquee-objects.png")
        ok = yield from clear_selection()
        check(ok, "Marquee pick: a click on empty space clears it (%r)" % (selection(),))
        for index, limit in ((1, 8), (2, 12), (3, 6)):
            ok = yield set_mode(0)
            require(ok, "Marquee pick: Objects mode is on")
            ok = yield set_mode(index)
            require(ok, "Marquee pick: %s mode is on (%r)" % (MODES[index], prop("natronGeoPickMode")))
            ok = yield ("until", lambda: count() == 0, PICK_TIMEOUT_S)
            require(ok, "Marquee pick: %s mode starts with nothing picked (%r)" % (MODES[index], pattern()))
            yield settle()
            before = pixels()
            marquee(start, end)
            ok = yield ("until", lambda: count() >= 1, PICK_TIMEOUT_S)
            check(ok and count() <= limit, "Marquee pick: a marquee selects the cube's %s (%d, at most %d, %r)"
                  % (MODES[index], count(), limit, pattern()))
            leave()
            yield settle()
            after = pixels()
            if MODES[index] == "points":
                # A front view of the cube projects its 8 points onto the 4 corners of the square, and a
                # point marker is only a few pixels wide, so each corner is counted at full resolution.
                corners = [centre + QPoint(sx * half_w, sy * half_h) for sx in (-1, 1) for sy in (-1, 1)]
                drawn = [changed_near(before, after, c) for c in corners]
                check(min(drawn) >= MIN_MARKER_PIXELS,
                      "Marquee pick: a marker is drawn at each projected corner (changed pixels %r, wanted %d each)"
                      % (drawn, MIN_MARKER_PIXELS))
            else:
                n = changed_pixels(before, after, region)
                check(n >= MIN_CHANGED, "Marquee pick: the marqueed %s are drawn (%d changed)" % (MODES[index], n))
            shot("m626-feat-marquee-%s.png" % MODES[index])

        section("Component pick")
        ok = yield set_mode(0)
        require(ok, "Component pick: Objects mode is on")
        ok = yield set_mode(1)
        require(ok, "Component pick: Points mode is on")
        ok = yield ("until", lambda: count() == 0 and bool(prop("natronGeoComponents")), PICK_TIMEOUT_S)
        check(bool(prop("natronGeoComponents")), "Component pick: components are pickable on native geometry")
        yield settle()
        before = pixels()
        hit = yield from pick_until(around(corner), lambda: count() == 1)
        if check(hit is not None, "Component pick: a click on the cube's corner selects one point (%r)" % (pattern(),)):
            yield settle()
            check(changed_near(before, pixels(), hit) > 0, "Component pick: the picked point is drawn highlighted at %d,%d" % (hit.x(), hit.y()))
            shot("m626-feat-point.png")
        ok = yield set_mode(0)
        require(ok, "Component pick: Objects mode is on again")
        ok = yield set_mode(2)
        require(ok, "Component pick: Edges mode is on")
        ok = yield ("until", lambda: count() == 0, PICK_TIMEOUT_S)
        yield settle()
        hit = yield from pick_until(around(side, radius=4, step=2), lambda: count() == 1)
        if check(hit is not None, "Component pick: a click on the cube's right side selects one edge (%r)" % (pattern(),)):
            ok = yield ("until", lambda: guide_count("SelectedEdges") == 1, PICK_TIMEOUT_S)
            check(ok, "Component pick: the view draws the picked edge as the SelectedEdges guide (%d)" % guide_count("SelectedEdges"))
            yield settle()
            shot("m626-feat-edge.png")
        ok = yield set_mode(0)
        require(ok, "Component pick: Objects mode is on again")
        ok = yield set_mode(3)
        require(ok, "Component pick: Primitives mode is on")
        ok = yield ("until", lambda: count() == 0, PICK_TIMEOUT_S)
        yield settle()
        before = pixels()
        hit = yield from pick_until(around(centre), lambda: count() == 1)
        if check(hit is not None, "Component pick: a click on the cube's face selects one primitive (%r)" % (pattern(),)):
            yield settle()
            leave()
            n = changed_pixels(before, pixels(), region)
            check(n >= MIN_CHANGED, "Component pick: the picked primitive is drawn (%d changed)" % n)
            shot("m626-feat-primitive.png")
        ok = yield set_mode(0)
        require(ok, "Component pick: Objects mode is on again")

        section("GeoDisplay guides")
        leave()
        yield settle()
        before = pixels()
        viewer.getParam("pointMarkers").setValue(True)
        ok = yield ("until", lambda: guide("PointMarkers") is not None and guide_count("PointMarkers") > 0, POLL_TIMEOUT_S)
        require(ok, "GeoDisplay guides: Point Markers authors the PointMarkers guide (%r)" % (guide("PointMarkers"),))
        count0, width0, version0 = guide("PointMarkers")
        yield settle()
        n = changed_pixels(before, pixels(), region, step=1)
        check(n >= 8, "GeoDisplay guides: the point markers are drawn (%d changed pixels)" % n)
        shot("m626-feat-guides.png")
        viewer.getParam("pointSize").setValue(3.0)
        ok = yield ("until", lambda: guide("PointMarkers") is not None and abs(guide("PointMarkers")[1] - width0 * 3.0) <= 1e-4 * max(1.0, width0 * 3.0),
                    POLL_TIMEOUT_S)
        check(ok, "GeoDisplay guides: Point Size 3 triples the markers' width (%r, was %r)" % (guide("PointMarkers"), [count0, width0, version0]))
        yield settle()
        n3 = changed_pixels(before, pixels(), region, step=1)
        check(n3 > n, "GeoDisplay guides: larger markers cover more pixels (%d against %d)" % (n3, n))
        viewer.getParam("pointSize").setValue(1.0)
        viewer.getParam("pointMarkers").setValue(False)
        ok = yield ("until", lambda: guide_count("PointMarkers") == 0, POLL_TIMEOUT_S)
        check(ok, "GeoDisplay guides: turning Point Markers off removes the guide (%r)" % (guide("PointMarkers"),))

        section("Prim handles")
        navigation.setValue(MAYA_PRESET)
        pick_tool("sceneToolSelect", "Select")
        yield settle()
        plain = pixels()
        pick_tool("sceneToolTranslate", "Translate")
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        require(ok, "Prim handles: the translate tool draws Xform's arrows (%r)" % (sorted(handles()),))
        yield settle()
        arrow = handles()[TRANSLATE_X]
        with_handles = pixels()
        n = changed_near(plain, with_handles, QPoint(int(arrow.x()), int(arrow.y())), radius=8)
        check(n > 0, "Prim handles: the X arrow is drawn at %d,%d (%d changed pixels)" % (arrow.x(), arrow.y(), n))
        shot("m626-feat-handles.png")
        before = values(translate)
        check(drag_handle(TRANSLATE_X, QPointF(80.0, 0.0)), "Prim handles: the X arrow can be grabbed")
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: scene_drawn() and abs(translate.getValue(0) - before[0]) > 1e-4, POLL_TIMEOUT_S)
        after = values(translate)
        check(ok and abs(after[1] - before[1]) < 1e-4 and abs(after[2] - before[2]) < 1e-4,
              "Prim handles: a drag of the X arrow moves Xform along X only (%r -> %r)" % (before, after))
        pick_tool("sceneToolSelect", "Select")
        ok = yield ("until", lambda: not handles(), POLL_TIMEOUT_S)
        check(ok, "Prim handles: the Select tool draws no arrows (%r)" % (sorted(handles()),))
        yield settle()
        navigation.setValue(DEFAULT_NAVIGATION_PRESET)

        section("Delegate switch")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, scatter), "connect the Viewer to Scatter")
        ok = yield ("until", lambda: scene_drawn() and prop("natronGeoShownPoints", 0) == COUNT, POLL_TIMEOUT_S)
        require(ok, "Delegate switch: the view shows the scattered points (%r shown, %r)"
                % (prop("natronGeoShownPoints"), prop("natronSceneError")))
        require(on_storm(), "Delegate switch: the view starts on Storm (%r)" % (prop("natronSceneRenderer"),))
        key(Qt.Key_A)
        yield from repaint()
        n = drawn_pixels("m626-feat-storm-before")
        check(n >= MIN_DRAWN, "Delegate switch: Storm draws the points (%d drawn pixels, wanted %d)" % (n, MIN_DRAWN))
        usable = yield from pick_renderer("Cycles")
        if not usable:
            report("SKIP Cycles is not available in this build")
            return
        ok = yield ("until", lambda: prop("natronSceneRenderer") == CYCLES_ID, POLL_TIMEOUT_S)
        require(ok, "Delegate switch: picking Cycles switches the view (%r)" % (prop("natronSceneRenderer"),))
        check(not prop("natronSceneRendererError"), "Delegate switch: no renderer error on Cycles (%r)" % (prop("natronSceneRendererError"),))
        max_samples = viewer.getParam("maxSamples")
        if max_samples is not None:
            max_samples.setValue(MAX_SAMPLES)
        ok = yield ("until", lambda: (prop("natronSceneSamples", 0) or 0) >= 1 and (prop("natronSceneDrawnSamples", 0) or 0) >= 1,
                    REFINE_TIMEOUT_S)
        require(ok, "Delegate switch: Cycles draws a frame (samples %r, drawn %r)" % (prop("natronSceneSamples"), prop("natronSceneDrawnSamples")))
        yield from repaint()
        n = drawn_pixels("m626-feat-cycles")
        check(n >= MIN_DRAWN, "Delegate switch: Cycles draws the points (%d drawn pixels, wanted %d)" % (n, MIN_DRAWN))
        usable = yield from pick_renderer("Storm")
        require(usable, "Delegate switch: the Renderer submenu has Storm")
        ok = yield ("until", lambda: on_storm() and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "Delegate switch: picking Storm shows the points again (%r, %r)" % (prop("natronSceneRenderer"), prop("natronSceneError")))
        yield from repaint()
        n = drawn_pixels("m626-feat-storm-after")
        check(n >= MIN_DRAWN // 2, "Delegate switch: Storm draws the points again (%d drawn pixels, wanted %d)" % (n, MIN_DRAWN // 2))
        check(not prop("natronSceneRendererError"), "Delegate switch: no renderer error back on Storm (%r)" % (prop("natronSceneRendererError"),))

    def restore():
        navigation.setValue(original_navigation)
        transform_target.setValue(original_target)

    def all_steps():
        try:
            yield from steps()
        finally:
            restore()

    run(all_steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
