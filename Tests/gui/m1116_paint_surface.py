"""Painting a GeoPaintSurface in the 3D view.

Graph: GeoPrimitive (grid, 4 x 4) and GeoPaintSurface -> GeoMerge -> Viewer1. The grid gives the
view something to frame; the view is put in the top orthographic view (C) and framed (A), so the
paint surface's default projection plane (y = 0, facing up) fills it. With the GeoPaintSurface's
settings panel open the view paints it. The surface is read back from the view's published
properties (natronGeoPaintSurfacePolygons / Holes / Area / Radius / Cursor), which summarise the
node's current surface.

Checks:
  - hovering draws the brush where the cursor meets the plane, and the key hint line shows;
  - part-way through a paint drag and an erase drag, with the button held, the preview is drawn
    (natronGeoPaintSurfacePreview > 0) and the surface is not yet changed;
  - a left drag paints one polygon whose area matches a capsule of the stroke's length;
  - a second, crossing drag merges into one polygon with less area than the two apart;
  - Ctrl+Z pressed while the pen is down undoes nothing;
  - a Ctrl drag across one arm splits the surface into two polygons and lowers the area;
  - a Ctrl drag over empty space changes nothing and adds no undo step;
  - Undo twice in the Edit menu brings back the crossing strokes, then the first stroke alone;
  - the wheel scales the brush by 1.1, Shift+wheel by 1.02, a Ctrl+Shift drag by exp(dx / 100),
    and each of those is one undo step;
  - captioned screenshots of the paint and erase previews and of the painted, erased and undone
    surfaces.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and
results.txt go to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every
check passed.
"""
import math
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
# Navigation preset whose drags all need Alt, so plain, Ctrl and Ctrl+Shift drags reach the brush.
ALT_NAVIGATION_PRESET = 1
GRID_SIZE = 4.
BRUSH_PIXELS = 20.
ARM_PIXELS = 150
DRAG_STEPS = 40

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QColor, QGuiApplication, QMouseEvent, QPainter, QWheelEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QMainWindow

    import guitest
    from guitest import OUT, check, finish, menu_of, plugin_problem, report, require, run, section, viewer_up, widgets_of

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(ALT_NAVIGATION_PRESET)

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(1)
    grid.getParam("gridSize").set(GRID_SIZE, GRID_SIZE)
    paint = make("GeoPaintSurface")
    merge = make("GeoMerge")
    require(merge.connectInput(0, grid), "connect the GeoMerge to the grid")
    require(merge.connectInput(1, paint), "connect the GeoMerge to the GeoPaintSurface")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    grid.setPosition(0, 0)
    paint.setPosition(200, 0)
    merge.setPosition(100, 120)
    viewer.setPosition(100, 240)
    paint_name = paint.getScriptName()
    radius = paint.getParam("radius")
    require(radius is not None, "GeoPaintSurface has a radius parameter")

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def key(k, modifiers=Qt.NoModifier):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def mouse(kind, pos, button, buttons, modifiers=Qt.NoModifier):
        v = view()
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers))

    def hover(pos):
        mouse(QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()
        view().repaint()
        QApplication.processEvents()

    def press(pos, modifiers=Qt.NoModifier):
        mouse(QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)

    def moves(start, end, modifiers=Qt.NoModifier, steps=DRAG_STEPS):
        for i in range(1, steps + 1):
            mouse(QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton, modifiers)

    def release(pos, modifiers=Qt.NoModifier):
        mouse(QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()

    def drag(start, end, modifiers=Qt.NoModifier):
        press(start, modifiers)
        moves(start, end, modifiers)
        release(end, modifiers)

    def wheel(pos, steps, modifiers=Qt.NoModifier):
        v = view()
        e = QWheelEvent(QPointF(pos), QPointF(v.mapToGlobal(pos)), QPoint(0, 0), QPoint(0, int(120 * steps)),
                        Qt.NoButton, modifiers, Qt.NoScrollPhase, False)
        QApplication.sendEvent(v, e)
        QApplication.processEvents()

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def target():
        return str(prop("natronGeoPaintSurfaceTarget", "") or "")

    def cursor():
        return [float(x) for x in (prop("natronGeoPaintSurfaceCursor", []) or [])]

    def polygons():
        return int(prop("natronGeoPaintSurfacePolygons", -1))

    def preview():
        return int(prop("natronGeoPaintSurfacePreview", 0) or 0)

    def area():
        return float(prop("natronGeoPaintSurfaceArea", -1.))

    def refresh():
        v = view()
        v.repaint()
        QApplication.processEvents()

    def surface_is(count, predicate=lambda a: True):
        refresh()
        return polygons() == count and predicate(area())

    def edit_menu_actions():
        for win in QApplication.topLevelWidgets():
            if not isinstance(win, QMainWindow) or win.menuBar() is None:
                continue
            for act in win.menuBar().actions():
                menu = menu_of(act)
                if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                    return menu.actions()
        return []

    def undo_action():
        for a in edit_menu_actions():
            if a.text().replace("&", "").startswith("Undo"):
                return a
        return None

    def undo_text():
        a = undo_action()
        return a.text().replace("&", "") if a is not None and a.isEnabled() else ""

    def undo():
        a = undo_action()
        require(a is not None and a.isEnabled(), "the Edit menu offers an enabled Undo")
        a.trigger()
        QApplication.processEvents()

    def captioned_shot(name, caption):
        v = view()
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage().copy(top_left.x(), top_left.y(), v.width(), v.height())
        painter = QPainter(image)
        painter.fillRect(0, 0, image.width(), 28, QColor(0, 0, 0, 180))
        painter.setPen(QColor(255, 255, 255))
        painter.drawText(8, 19, caption)
        painter.end()
        path = os.path.join(OUT, name + ".png")
        report("NOTE caption %s: %s" % (name, caption))
        report(("SHOT " if image.save(path) else "NOTE could not save ") + path)

    def close(a, b, tolerance):
        return abs(a - b) <= tolerance * max(abs(a), abs(b), 1e-12)

    def steps():
        require(viewer.connectInput(0, merge), "connect the Viewer to the GeoMerge")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()

        open_panel(paint)
        ok = yield ("until", lambda: target() == paint_name, POLL_TIMEOUT_S)
        require(ok, "with its settings panel open the view paints the GeoPaintSurface (target %r)" % (target(),))

        section("cursor")
        v = view()
        centre = QPoint(v.width() // 2, v.height() // 2)
        hover(centre)
        ok = yield ("until", lambda: len(cursor()) == 3, POLL_TIMEOUT_S)
        require(ok, "hovering the plane draws the brush where the cursor meets it (%r)" % (cursor(),))
        at_centre = cursor()
        check(abs(at_centre[1]) < 1e-6, "the brush lies on the plane y = 0 (%r)" % (at_centre,))
        hover(centre + QPoint(100, 0))
        ok = yield ("until", lambda: len(cursor()) == 3 and cursor() != at_centre, POLL_TIMEOUT_S)
        require(ok, "the brush follows the cursor")
        aside = cursor()
        world_per_pixel = math.hypot(aside[0] - at_centre[0], aside[2] - at_centre[2]) / 100.
        report("NOTE world units per pixel %g" % world_per_pixel)
        require(world_per_pixel > 0., "the view maps pixels to the plane")
        hint = str(prop("natronGeoPaintSurfaceHint", ""))
        check("erase" in hint and "Wheel" in hint and "Shift+wheel" in hint, "the hint line lists the keys (%r)" % hint)
        r = BRUSH_PIXELS * world_per_pixel
        radius.setValue(r)
        arm = ARM_PIXELS * world_per_pixel
        yield settle()
        check(polygons() == 0, "the surface starts empty (%d polygons)" % polygons())

        section("paint")
        press(centre - QPoint(ARM_PIXELS, 0))
        moves(centre - QPoint(ARM_PIXELS, 0), centre + QPoint(ARM_PIXELS, 0))
        refresh()
        check(preview() > 0, "a drag in progress draws its preview (%d pieces)" % preview())
        check(polygons() == 0, "the surface is unchanged until the button is released (%d)" % polygons())
        yield settle()
        refresh()
        captioned_shot("m1116-paint-preview", "A stroke being painted: its preview in Paint Color, before release")
        release(centre + QPoint(ARM_PIXELS, 0))
        refresh()
        check(preview() == 0, "the preview goes once the stroke lands (%d pieces)" % preview())
        ok = yield ("until", lambda: surface_is(1), POLL_TIMEOUT_S)
        check(ok, "a left drag paints one polygon (%d)" % polygons())
        first = area()
        capsule = 2. * arm * 2. * r + math.pi * r * r
        report("NOTE first stroke area %g, capsule %g" % (first, capsule))
        check(close(first, capsule, 0.08), "the stroke's area matches its capsule (%g vs %g)" % (first, capsule))
        check("Paint Surface" in undo_text(), "the stroke is an undo step (%r)" % undo_text())

        drag(centre - QPoint(0, ARM_PIXELS), centre + QPoint(0, ARM_PIXELS))
        ok = yield ("until", lambda: surface_is(1, lambda a: a > first * 1.5), POLL_TIMEOUT_S)
        crossed = area()
        check(ok, "a crossing drag merges into one polygon (%d, area %g)" % (polygons(), crossed))
        check(crossed < 2. * first - 2. * r * 2. * r * 0.9, "the crossing area counts once (%g vs two strokes %g)" % (crossed, 2. * first))
        yield settle()
        captioned_shot("m1116-crossing", "Two crossing strokes merge into one painted polygon")

        section("undo while painting")
        steps_before = undo_text()
        v.activateWindow()
        v.setFocus()
        press(centre + QPoint(-ARM_PIXELS, 60))
        moves(centre + QPoint(-ARM_PIXELS, 60), centre + QPoint(-ARM_PIXELS // 2, 60))
        QTest.keyClick(v, Qt.Key_Z, Qt.ControlModifier)
        QApplication.processEvents()
        check(surface_is(1) and close(area(), crossed, 1e-9), "Ctrl+Z with the pen down undid nothing")
        release(centre + QPoint(-ARM_PIXELS // 2, 60))
        ok = yield ("until", lambda: (refresh() or True) and area() > crossed * 1.01, POLL_TIMEOUT_S)
        check(ok, "the stroke painted while Ctrl+Z was pressed lands (%g)" % area())
        undo()
        ok = yield ("until", lambda: surface_is(1, lambda a: close(a, crossed, 1e-9)), POLL_TIMEOUT_S)
        check(ok and undo_text() == steps_before, "undo takes that stroke back (%g, %r)" % (area(), undo_text()))

        section("erase")
        cut = centre + QPoint(ARM_PIXELS // 2, 0)
        cut_start = cut - QPoint(0, 3 * int(BRUSH_PIXELS))
        cut_end = cut + QPoint(0, 3 * int(BRUSH_PIXELS))
        press(cut_start, Qt.ControlModifier)
        moves(cut_start, cut_end, Qt.ControlModifier)
        refresh()
        check(preview() > 0, "an erase in progress draws its preview (%d pieces)" % preview())
        yield settle()
        refresh()
        captioned_shot("m1116-erase-preview", "An erase stroke being drawn: its preview in Erase Color, before release")
        release(cut_end, Qt.ControlModifier)
        ok = yield ("until", lambda: surface_is(2, lambda a: a < crossed), POLL_TIMEOUT_S)
        erased = area()
        check(ok, "a Ctrl drag across one arm cuts it off (%d polygons, area %g of %g)" % (polygons(), erased, crossed))
        check("Erase Surface" in undo_text(), "the erase is an undo step (%r)" % undo_text())
        yield settle()
        captioned_shot("m1116-erased", "A Ctrl drag across the right arm erases a gap, leaving two polygons")

        erase_step = undo_text()
        corner = QPoint(40, 40)
        drag(corner, corner + QPoint(60, 0), Qt.ControlModifier)
        yield settle()
        check(surface_is(2, lambda a: close(a, erased, 1e-12)) and undo_text() == erase_step,
              "erasing empty space changes nothing and adds no undo step (%r)" % undo_text())

        section("undo")
        undo()
        ok = yield ("until", lambda: surface_is(1, lambda a: close(a, crossed, 1e-9)), POLL_TIMEOUT_S)
        check(ok, "the first undo brings back the crossing strokes (%d, %g)" % (polygons(), area()))
        undo()
        ok = yield ("until", lambda: surface_is(1, lambda a: close(a, first, 1e-9)), POLL_TIMEOUT_S)
        check(ok, "the second undo leaves the first stroke alone (%d, %g vs %g)" % (polygons(), area(), first))
        yield settle()
        captioned_shot("m1116-undone", "Two undos leave the first stroke")

        section("resize")
        hover(centre)
        start = radius.getValue()
        wheel(centre, 1)
        ok = yield ("until", lambda: close(radius.getValue(), start * 1.1, 1e-6), POLL_TIMEOUT_S)
        check(ok, "the wheel scales the brush by 1.1 (%g from %g)" % (radius.getValue(), start))
        check("Resize Brush" in undo_text(), "the wheel is an undo step (%r)" % undo_text())
        wheel(centre, 1, Qt.ShiftModifier)
        ok = yield ("until", lambda: close(radius.getValue(), start * 1.1 * 1.02, 1e-6), POLL_TIMEOUT_S)
        check(ok, "Shift+wheel scales the brush by 1.02 (%g)" % radius.getValue())
        undo()
        ok = yield ("until", lambda: close(radius.getValue(), start * 1.1, 1e-6), POLL_TIMEOUT_S)
        check(ok, "undo takes back one wheel step (%g)" % radius.getValue())
        undo()
        ok = yield ("until", lambda: close(radius.getValue(), start, 1e-6), POLL_TIMEOUT_S)
        check(ok, "a second undo takes back the other (%g)" % radius.getValue())
        drag(centre, centre + QPoint(50, 0), Qt.ControlModifier | Qt.ShiftModifier)
        ok = yield ("until", lambda: close(radius.getValue(), start * math.exp(0.5), 1e-3), POLL_TIMEOUT_S)
        check(ok, "a Ctrl+Shift drag scales the brush (%g, expected %g)" % (radius.getValue(), start * math.exp(0.5)))
        check(surface_is(1, lambda a: close(a, first, 1e-9)), "resizing paints nothing")
        undo()
        ok = yield ("until", lambda: close(radius.getValue(), start, 1e-6), POLL_TIMEOUT_S)
        check(ok, "one undo takes back the whole resize drag (%g)" % radius.getValue())
        hover(centre)
        yield settle()
        captioned_shot("m1116-brush", "The brush circle on the plane, with the key hint line")

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
