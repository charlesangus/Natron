"""Native geometry follows the view's renderer: Storm draws it from the scene index, Cycles from the
viewer's natrongeo layer, and a switch to Cycles and back to Storm shows it in both.

Graph: GeoPrimitive (card) -> GeoScatter (COUNT points, pscale large enough to cover the card) ->
Viewer1. The view is framed (A).

Checks:
  - on Storm the points are drawn (pixels in the view differ from its background) and no
    natrongeo layer is staged (natronGeoLayerStaged false);
  - picking Cycles stages the layer (natronGeoLayerStaged true) and Cycles draws the points;
  - a scatter edit made while Cycles renders refreshes the Cycles layer in place (natronGeoRefreshes
    rises) and Cycles shows the edited detail (natronGeoShownPoints moves off the Storm count);
  - picking Storm again leaves the layer out, draws the points again, and shows the edited detail
    rather than the one Storm last drew (natronGeoShownPoints equals the Cycles count).

The edit is a single value change between the switches, not a drag in progress across them.

Skips the Cycles part (exit 0 on the Storm checks) when the Renderer submenu has no available
Cycles entry. Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
REFINE_TIMEOUT_S = 180.0
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
STORM_ID = "HdStormRendererPlugin"
CYCLES_ID = "HdCyclesPlugin"
MAX_SAMPLES = 4
COUNT = 300
PSCALE = 0.12
HUD_MARGIN = 28
CORNER_INSET = 12
DIFFERENCE = 12
MIN_PIXELS = 200

try:
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import check, finish, plugin_problem, report, require, run, section, shot, viewer_up, widgets_of

    card = app.createNode("GeoPrimitive")
    require(card is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    card.getParam("type").setValue(0)
    scatter = app.createNode("GeoScatter")
    require(scatter is not None, "create GeoScatter", plugin_problem("GeoScatter"))
    scatter.getParam("generate").setValue(0)
    scatter.getParam("totalCount").setValue(COUNT)
    scatter.getParam("relaxPoints").setValue(False)
    scatter.getParam("useOutputRadiusAttribute").setValue(True)
    scatter.getParam("scaleRadiiBy").setValue(1000.0)
    scatter.getParam("useMaxRelaxRadius").setValue(True)
    scatter.getParam("maxRelaxRadius").setValue(PSCALE)
    require(scatter.connectInput(0, card), "connect the GeoScatter to the card")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    card.setPosition(0, 0)
    scatter.setPosition(0, 100)
    viewer.setPosition(0, 220)
    max_samples = viewer.getParam("maxSamples")

    _held = []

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
        return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not prop("natronSceneError")

    def layer_staged():
        return bool(prop("natronGeoLayerStaged", False))

    def refreshes():
        return int(prop("natronGeoRefreshes", 0) or 0)

    def shown_points():
        return int(prop("natronGeoShownPoints", -1) or 0)

    def main_gui():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            _held.append(guis[0])
            return guis[0]
        return None

    def repaint():
        t0 = time.time() * 1000.0
        v = view()
        if v is not None:
            v.update()
        ok = yield ("until", lambda: (prop("natronSceneLastPaintMs", 0) or 0) >= t0, POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        return ok

    def frame_all():
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_A)
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)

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

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def rgb(image, x, y):
        c = image.pixelColor(x, y)
        return (c.red(), c.green(), c.blue())

    def drawn_pixels(name):
        """The pixels of the view, sampled every other one inside the HUD margins, that differ from
        the colour of its top-left corner, which the framed card leaves as background."""
        shot(name + ".png")
        image = crop()
        if image is None:
            return 0
        background = rgb(image, CORNER_INSET, HUD_MARGIN + CORNER_INSET)
        n = 0
        for y in range(HUD_MARGIN, image.height() - HUD_MARGIN, 2):
            for x in range(0, image.width(), 2):
                if any(abs(p - q) > DIFFERENCE for p, q in zip(rgb(image, x, y), background)):
                    n += 1
        report("NOTE %s: %d drawn pixels against background %r" % (name, n, background))
        return n

    def on_storm():
        return prop("natronSceneRenderer") == STORM_ID and prop("natronSceneActiveRenderer", STORM_ID) == STORM_ID

    def steps():
        gui = main_gui()
        if gui is not None:
            gui.resize(1920, 1080)
        require(viewer.connectInput(0, scatter), "connect the Viewer to the GeoScatter")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the points (%r)" % (prop("natronSceneError"),))
        require(on_storm(), "the view starts on Storm (%r)" % (prop("natronSceneRenderer"),))
        yield from frame_all()
        yield from repaint()

        section("Storm")
        check(not layer_staged(), "Storm stages no natrongeo layer for the points")
        check(drawn_pixels("m624-storm-before") >= MIN_PIXELS, "Storm draws the points")
        storm_points = shown_points()
        check(storm_points > 0, "Storm shows the scattered detail (%d points)" % storm_points)

        section("Cycles")
        usable = yield from pick_renderer("Cycles")
        if not usable:
            report("SKIP Cycles is not available in this build")
            return
        ok = yield ("until", lambda: prop("natronSceneRenderer") == CYCLES_ID, POLL_TIMEOUT_S)
        require(ok, "picking Cycles switches the view (%r)" % (prop("natronSceneRenderer"),))
        check(not prop("natronSceneRendererError"), "no renderer error on Cycles (%r)" % (prop("natronSceneRendererError"),))
        if max_samples is not None:
            max_samples.setValue(MAX_SAMPLES)
        ok = yield ("until", layer_staged, POLL_TIMEOUT_S)
        check(ok, "Cycles renders the points from the staged natrongeo layer")
        ok = yield ("until", lambda: (prop("natronSceneSamples", 0) or 0) >= 1 and (prop("natronSceneDrawnSamples", 0) or 0) >= 1,
                    REFINE_TIMEOUT_S)
        require(ok, "Cycles draws a frame (samples %r, drawn %r)" % (prop("natronSceneSamples"), prop("natronSceneDrawnSamples")))
        yield from repaint()
        check(drawn_pixels("m624-cycles") >= MIN_PIXELS, "Cycles draws the points")

        # An edit while Cycles renders: Storm must come back on it, not on the detail it last drew.
        before = refreshes()
        scatter.getParam("totalCount").setValue(COUNT // 2)
        ok = yield ("until", lambda: refreshes() > before, POLL_TIMEOUT_S)
        check(ok, "the edit reaches the Cycles layer in place (%r)" % (prop("natronGeoRefreshes"),))
        ok = yield ("until", lambda: shown_points() not in (-1, storm_points), POLL_TIMEOUT_S)
        cycles_points = shown_points()
        check(ok and storm_points - cycles_points == COUNT - COUNT // 2,
              "Cycles shows the edited detail (%d points, Storm showed %d)" % (cycles_points, storm_points))

        section("Storm again")
        usable = yield from pick_renderer("Storm")
        require(usable, "the Renderer submenu has Storm")
        ok = yield ("until", lambda: on_storm() and not layer_staged() and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "picking Storm leaves the layer out and shows the points (%r, staged %r, %r)"
                % (prop("natronSceneRenderer"), layer_staged(), prop("natronSceneError")))
        yield from repaint()
        check(drawn_pixels("m624-storm-after") >= MIN_PIXELS // 2, "Storm draws the points again")
        check(shown_points() == cycles_points,
              "Storm shows the detail edited under Cycles, not the one it last drew (%d points, Cycles %d, Storm before %d)"
              % (shown_points(), cycles_points, storm_points))
        check(not prop("natronSceneRendererError"), "no renderer error back on Storm (%r)" % (prop("natronSceneRendererError"),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
