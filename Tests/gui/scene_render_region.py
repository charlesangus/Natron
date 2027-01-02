"""The scene view's render region: the active USDRenderSettings node's Data Window, edited in the view.

Graph: USDRead(scene-render-region.usda) into USDRenderSettings (Make Active, camera /World/Cam) into Viewer1.
The view looks through /World/Cam. The fixture has a cube at the origin, which the camera centres,
lit by a distant light; the cube spans about NDC x 0.31 to 0.69 and the region crops through it.

- On Storm the Render Region button is on but disabled-looking: its tooltip says why, and the
  region's rectangle is inert.
- On Storm, with the region off, the button is disabled; turned on, it stays enabled so that it can
  be turned off.
- On Cycles, with the region on (Alt+R, which checks the viewer's Enable Render Region), the Data
  Window knob set from Python moves the rectangle, and the render restarts and covers only the
  region: a point just inside it keeps the full render's colour, one just outside it is dimmed.
- A region moved off the view pauses the delegate and keeps its engine: brought back, the render
  goes on without a new engine. An empty Data Window shows "Data Window is empty" in the view.
- A drag of the top-right handle writes the knob once, on release, and moves only that corner.
- Back on Storm the tool disables with its tooltip, with the rectangle shown dimmed.
- Save, reset and reload keep Enable Render Region and the Data Window.
- Destroying the USDRenderSettings node disables the tool with its tooltip, and the button with the
  region off.

Without Cycles the Region, Off view, Drag and Storm again sections are skipped; the others still run.

Assumes the scene view publishes natronSceneRenderRegionFrame: where NDC 0..1 lands in the view,
as [x, y, width, height] in bottom-up device pixels, empty unless it looks through the settings
camera; and natronSceneRenderRegionLookingThrough, whether it does.

Screenshots, one file each: scene_render_region_over_render.png, scene_render_region_storm.png and
scene_render_region_no_settings.png.

Run through Tests/gui/run-gui-test.sh, at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 60.0
REFINE_TIMEOUT_S = 120.0
# Cycles defaults to 1024 samples, which a CI runner does not reach within the refine timeout.
CAPPED_SAMPLES = 8
SETTLE_MS = 700
STARTUP_TIMEOUT_S = 60.0
STORM_ID = "HdStormRendererPlugin"
CYCLES_ID = "HdCyclesPlugin"
CAMERA = "/World/Cam"
REGION = (0.5, 0.2, 0.8, 0.8)
# Overscan three frame widths right of the frame, past any viewport the frame fits in.
OFF_VIEW_REGION = (3.0, 0.2, 3.5, 0.8)
EMPTY_REGION = (0.6, 0.2, 0.6, 0.8)
# Half a probe pitch either side of the region's left edge, in NDC x, at the frame's vertical centre.
PROBE_DX = 0.03
# Off the cube, left of the region: the empty background the probes on the cube must stand out from.
EMPTY_PROBE = (0.1, 0.5)
MIN_CUBE_CONTRAST = 40
DRAG_PX = (60, -40)
TOLERANCE = 0.02
KNOB = "enableRenderRegion"
STORM_TIP = "Storm renders the whole view"
NO_SETTINGS_TIP = "Add a USDRenderSettings node to set a render region"
# USDRead's Initial Draw menu index for Geometry: a new USDRead boxes its top-level prims, and a boxed
# /World leaves the cube out of both the Storm view and the Cycles render.
INITIAL_DRAW_GEOMETRY = 3

try:
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication

    from guitest import FIXTURES, OUT, check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    PROJECT_PATH = os.path.join(OUT, "scene_render_region.ntpz")

    read = app.createNode("USDRead")
    require(read is not None, "create USDRead", plugin_problem("USDRead"))
    read.getParam("initialDraw").setValue(INITIAL_DRAW_GEOMETRY)
    read.getParam("filename").setValue(os.path.join(FIXTURES, "scene-render-region.usda"))
    settings = app.createNode("USDRenderSettings")
    require(settings is not None, "create USDRenderSettings", plugin_problem("USDRenderSettings"))
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    read.setPosition(0, 0)
    settings.setPosition(0, 100)
    viewer.setPosition(0, 200)

    # A child widget's wrapper dies with its parent's, and a menu's with the event that made it.
    _held = []

    def hold(w):
        if w is not None:
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def converged():
        return (scene_drawn() and bool(prop("natronSceneRefineConverged"))
                and prop("natronSceneSamples") == CAPPED_SAMPLES)

    def button():
        for w in widgets_of("QPushButton"):
            if w.objectName() == KNOB and w.isVisible():
                return hold(w)
        return None

    def button_is(checked, enabled):
        b = button()
        return b is not None and b.isChecked() == checked and b.isEnabled() == enabled

    def tip():
        b = button()
        return b.toolTip() if b is not None else ""

    def region_knob():
        return settings.getParam("dataWindow")

    def set_region(values):
        settings.beginChanges()
        for i, v in enumerate(values):
            region_knob().setValue(v, i)
        settings.endChanges()

    def region_values():
        k = region_knob()
        return tuple(k.getValue(i) for i in range(4))

    def near(a, b, tol=1e-3):
        return all(abs(x - y) <= tol for x, y in zip(a, b))

    def frame():
        f = prop("natronSceneRenderRegionFrame")
        return [float(x) for x in f] if f is not None and len(f) == 4 else None

    def region_active():
        return bool(prop("natronSceneRenderRegionLookingThrough")) and frame() is not None

    def to_widget(nx, ny):
        """The view's widget point of an NDC point, rounded."""
        v = view()
        f = frame()
        dpr = v.devicePixelRatio()
        return QPoint(int(round((f[0] + nx * f[2]) / dpr)), int(round(v.height() - (f[1] + ny * f[3]) / dpr)))

    def colour_at(nx, ny):
        """The screen colour at an NDC point, median over a small block so a stray overlay line does
        not decide it."""
        v = view()
        QApplication.processEvents()
        p = v.mapToGlobal(to_widget(nx, ny))
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        samples = []
        for dy in range(-4, 5, 4):
            for dx in range(-4, 5, 4):
                c = image.pixelColor(p.x() + dx, p.y() + dy)
                samples.append((c.red(), c.green(), c.blue()))
        return tuple(sorted(c[i] for c in samples)[len(samples) // 2] for i in range(3))

    def luma(c):
        return 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2]

    def similar(a, b, tol=14):
        return all(abs(x - y) <= tol for x, y in zip(a, b))

    def activate_main_window():
        guis = [w for w in widgets_of("Gui") if w.isVisible()]
        if guis:
            hold(guis[0]).activateWindow()
            guis[0].raise_()
        QApplication.processEvents()

    def popup():
        return QApplication.activePopupWidget()

    def find_action(menu, pick):
        for a in menu.actions():
            if pick(a.text().replace("&", "")):
                return a
            sub = a.menu()
            if sub is not None:
                hold(a)
                found = find_action(hold(sub), pick)
                if found is not None:
                    return found
        return None

    def open_menu(v):
        """The menu's exec() blocks, so it runs from a timer while the steps keep polling."""
        state = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre),
                                                        Qt.NoModifier))
            state["closed"] = True

        QTimer.singleShot(0, go)
        return state

    def close_menus():
        for _ in range(4):
            p = popup()
            if p is None:
                return
            QTest.keyClick(p, Qt.Key_Escape)
            QApplication.processEvents()

    def pick_entry(pick):
        """Steps that pick the context menu entry whose label satisfies pick, in any submenu; returns
        whether there was one."""
        activate_main_window()
        state = open_menu(view())
        ok = yield ("until", lambda: popup() is not None, POLL_TIMEOUT_S)
        if not ok:
            return False
        action = find_action(hold(popup()), pick)
        found = action is not None and action.isEnabled()
        if found:
            action.trigger()
            QApplication.processEvents()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return found

    def mouse(v, kind, pos, buttons, changed):
        gp = v.mapToGlobal(pos)
        event = QMouseEvent(kind, QPointF(pos), QPointF(gp), changed, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)
        QApplication.processEvents()

    def enable_region():
        v = view()
        activate_main_window()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, Qt.Key_R, Qt.AltModifier)
        QApplication.processEvents()

    def cycles_steps():
        """The checks that need a delegate render, starting just after Cycles was picked."""
        ok = yield ("until", lambda: prop("natronSceneRenderer") == CYCLES_ID and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "picking Cycles switches the view (%r)" % (prop("natronSceneRenderer"),))
        check(not prop("natronSceneRendererError"), "no renderer error (%r)" % (prop("natronSceneRendererError"),))
        ok = yield ("until", lambda: region_active() and STORM_TIP not in tip(), POLL_TIMEOUT_S)
        check(ok, "on Cycles the tool's Storm tooltip is gone (%r)" % (tip(),))
        check(button().isEnabled(), "on Cycles the Render Region button is enabled")

        section("Region")
        viewer.getParam("maxSamples").set(CAPPED_SAMPLES)
        ok = yield ("until", lambda: prop("natronSceneMaxSamples") == CAPPED_SAMPLES, POLL_TIMEOUT_S)
        check(ok, "the Viewer's Max Samples caps the render (%r)" % (prop("natronSceneMaxSamples"),))
        set_region((0.0, 0.0, 1.0, 1.0))
        ok = yield ("until", converged, REFINE_TIMEOUT_S)
        check(ok, "the full render refines to its cap")
        yield ("sleep", SETTLE_MS)
        left, right = 0.5 - PROBE_DX, 0.5 + PROBE_DX
        full_left = colour_at(left, 0.5)
        full_right = colour_at(right, 0.5)
        full_empty = colour_at(*EMPTY_PROBE)
        report("NOTE full render at the probes: left %r right %r empty %r" % (full_left, full_right, full_empty))
        check(abs(luma(full_left) - luma(full_empty)) >= MIN_CUBE_CONTRAST
              and abs(luma(full_right) - luma(full_empty)) >= MIN_CUBE_CONTRAST,
              "the full render shows the lit cube at both probes, distinct from the background (%r, %r, empty %r)"
              % (full_left, full_right, full_empty))
        check(similar(full_left, full_right, 40), "the full render shows the cube across both probes")

        restarts = prop("natronSceneRestartCount")
        set_region(REGION)
        ok = yield ("until", lambda: frame() is not None and prop("natronSceneRestartCount") > restarts, POLL_TIMEOUT_S)
        check(ok, "setting the Data Window restarts the render (%r, was %r)" % (prop("natronSceneRestartCount"), restarts))
        ok = yield ("until", converged, REFINE_TIMEOUT_S)
        check(ok, "the region render refines to its cap")
        yield ("sleep", SETTLE_MS)
        check(near(region_values(), REGION), "the Data Window knob holds the region (%r)" % (region_values(),))
        inside = colour_at(right, 0.5)
        outside = colour_at(left, 0.5)
        report("NOTE region render at the probes: inside %r outside %r" % (inside, outside))
        check(abs(luma(inside) - luma(full_empty)) >= MIN_CUBE_CONTRAST,
              "a point inside the region shows the cube, not the background (%r, empty %r)" % (inside, full_empty))
        check(similar(inside, full_right), "a point inside the region keeps the full render's colour (%r, was %r)"
              % (inside, full_right))
        check(not similar(outside, full_left) and luma(outside) < luma(full_left),
              "a point outside the region is dimmed, not rendered (%r, was %r)" % (outside, full_left))
        check(not similar(inside, outside, 10), "the render shows inside the region and not outside (%r, %r)"
              % (inside, outside))
        shot("scene_render_region_over_render.png")

        moved_to = (0.55, 0.3, 0.85, 0.7)
        set_region(moved_to)
        ok = yield ("until", lambda: near(region_values(), moved_to), POLL_TIMEOUT_S)
        require(ok, "the Data Window takes the new values")
        yield ("sleep", SETTLE_MS)
        check(not similar(colour_at(0.52, 0.5), colour_at(0.6, 0.5), 10),
              "the rectangle moved: a point between the old and new left edges is now dimmed")
        set_region(REGION)
        yield ("until", lambda: near(region_values(), REGION), POLL_TIMEOUT_S)
        ok = yield ("until", converged, REFINE_TIMEOUT_S)

        section("Off view")
        restarts = prop("natronSceneRestartCount")
        set_region(OFF_VIEW_REGION)
        yield ("until", lambda: near(region_values(), OFF_VIEW_REGION), POLL_TIMEOUT_S)
        yield ("sleep", SETTLE_MS)
        check(not prop("natronSceneRendererError"), "a region off the view is no error (%r)"
              % (prop("natronSceneRendererError"),))
        set_region(REGION)
        ok = yield ("until", lambda: near(region_values(), REGION) and converged(), REFINE_TIMEOUT_S)
        check(ok, "the region back in view renders again")
        check(prop("natronSceneRestartCount") >= restarts,
              "the delegate kept its engine while the region was off the view: the restart count went on "
              "from %r (%r), where a new engine counts from 0" % (restarts, prop("natronSceneRestartCount")))

        set_region(EMPTY_REGION)
        ok = yield ("until", lambda: "Data Window is empty" in (prop("natronSceneRendererError") or ""), POLL_TIMEOUT_S)
        check(ok, "an empty Data Window says so in the view (%r)" % (prop("natronSceneRendererError"),))
        set_region(REGION)
        ok = yield ("until", lambda: not prop("natronSceneRendererError") and converged(), REFINE_TIMEOUT_S)
        check(ok, "a Data Window with an area again clears the message and renders (%r)"
              % (prop("natronSceneRendererError"),))

        section("Drag")
        v = view()
        start = REGION
        corner = to_widget(start[2], start[3])
        target = QPoint(corner.x() + DRAG_PX[0], corner.y() + DRAG_PX[1])
        f = frame()
        dpr = v.devicePixelRatio()
        want = (start[0], start[1], start[2] + DRAG_PX[0] * dpr / f[2], start[3] - DRAG_PX[1] * dpr / f[3])
        before = region_values()
        mouse(v, QEvent.MouseButtonPress, corner, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseMove, QPoint((corner.x() + target.x()) // 2, (corner.y() + target.y()) // 2),
              Qt.LeftButton, Qt.NoButton)
        mouse(v, QEvent.MouseMove, target, Qt.LeftButton, Qt.NoButton)
        check(near(region_values(), before, 1e-6), "the knob is not written while dragging (%r)" % (region_values(),))
        mouse(v, QEvent.MouseButtonRelease, target, Qt.NoButton, Qt.LeftButton)
        ok = yield ("until", lambda: not near(region_values(), before, 1e-6), POLL_TIMEOUT_S)
        check(ok, "the release writes the Data Window (%r)" % (region_values(),))
        yield ("sleep", SETTLE_MS)
        got = region_values()
        check(near(got, want, TOLERANCE), "only the dragged corner moved: %r, wanted about %r" % (got, want))
        ok = yield ("until", converged, REFINE_TIMEOUT_S)
        check(ok, "the render restarted for the dragged region and refined")
        set_region(REGION)
        yield ("until", lambda: near(region_values(), REGION), POLL_TIMEOUT_S)

        section("Storm again")
        found = yield from pick_entry(lambda t: t.startswith("Storm"))
        require(found, "the Renderer submenu has Storm")
        ok = yield ("until", lambda: prop("natronSceneRenderer") == STORM_ID and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "picking Storm switches the view (%r)" % (prop("natronSceneRenderer"),))
        ok = yield ("until", lambda: STORM_TIP in tip(), POLL_TIMEOUT_S)
        check(ok, "back on Storm the tool's tooltip says why (%r)" % (tip(),))
        check(bool(viewer.getParam(KNOB).get()), "Storm leaves Enable Render Region on")
        found = yield from pick_entry(lambda t: t.startswith("Cycles") and "unavailable" not in t)
        require(found, "the Renderer submenu has Cycles")
        ok = yield ("until", lambda: prop("natronSceneRenderer") == CYCLES_ID and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "picking Cycles switches the view back")

    def steps():
        gui = [w for w in widgets_of("Gui") if w.isVisible()]
        if gui:
            hold(gui[0]).resize(1920, 1080)
        require(settings.connectInput(0, read), "connect the USDRenderSettings to the USDRead")
        require(viewer.connectInput(0, settings), "connect the Viewer to the USDRenderSettings")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))

        camera = settings.getParam("camera")
        require(camera is not None, "USDRenderSettings has a camera parameter")
        ok = yield ("until", lambda: CAMERA in [str(o) for o in camera.getOptions()], POLL_TIMEOUT_S)
        require(ok, "the Camera menu lists %s" % CAMERA)
        camera.set([str(o) for o in camera.getOptions()].index(CAMERA))
        settings.getParam("makeActive").set(True)

        section("Look through")
        found = yield from pick_entry(lambda t: t == CAMERA)
        require(found, "the context menu's Look Through lists %s" % CAMERA)
        ok = yield ("until", lambda: prop("natronSceneLookThrough") == CAMERA and scene_drawn(), POLL_TIMEOUT_S)
        require(ok, "the view looks through %s (%r)" % (CAMERA, prop("natronSceneLookThrough")))
        ok = yield ("until", region_active, POLL_TIMEOUT_S)
        require(ok, "the view looks through the settings camera and publishes the region's frame (%r, %r)"
                % (prop("natronSceneRenderRegionLookingThrough"), frame()))

        section("Storm")
        check(prop("natronSceneRenderer") == STORM_ID, "the view starts on Storm (%r)" % (prop("natronSceneRenderer"),))
        require(button() is not None, "the scene top bar has a Render Region button")
        enable_region()
        ok = yield ("until", lambda: bool(viewer.getParam(KNOB).get()), POLL_TIMEOUT_S)
        check(ok, "Alt+R turns on the viewer's Enable Render Region")
        check(button().isChecked(), "the Render Region button is checked")
        ok = yield ("until", lambda: STORM_TIP in tip(), POLL_TIMEOUT_S)
        check(ok, "on Storm the tool's tooltip says why it does nothing (%r)" % (tip(),))
        yield ("sleep", SETTLE_MS)
        shot("scene_render_region_storm.png")

        section("Disabled")
        knob = viewer.getParam(KNOB)
        knob.set(False)
        ok = yield ("until", lambda: button_is(checked=False, enabled=False), POLL_TIMEOUT_S)
        check(ok, "on Storm, with the region off, the Render Region button is disabled (%r)" % (tip(),))
        knob.set(True)
        ok = yield ("until", lambda: button_is(checked=True, enabled=True), POLL_TIMEOUT_S)
        check(ok, "turned back on, the button is enabled so that it can be turned off")

        found = yield from pick_entry(lambda t: t.startswith("Cycles") and "unavailable" not in t)
        if found:
            yield from cycles_steps()
        else:
            report("SKIP the Region, Off view, Drag and Storm again checks: Cycles is not available in this build")

        section("Persistence")
        saved = region_values()
        require(app.saveProjectAs(PROJECT_PATH), "save the project to " + PROJECT_PATH)
        require(app.resetProject(), "reset the project (close it, keep the window)")
        yield ("sleep", SETTLE_MS)
        require(app.loadProject(PROJECT_PATH) is not None, "reopen " + PROJECT_PATH)
        ok = yield ("until", lambda: app.getNode("USDRenderSettings1") is not None and app.getNode("Viewer1") is not None,
                    POLL_TIMEOUT_S)
        require(ok, "the nodes are back after reopening")
        yield ("sleep", SETTLE_MS)
        loaded_viewer = app.getNode("Viewer1")
        loaded_settings = app.getNode("USDRenderSettings1")
        check(bool(loaded_viewer.getParam(KNOB).get()), "Enable Render Region survives the reload")
        got = tuple(loaded_settings.getParam("dataWindow").getValue(i) for i in range(4))
        check(near(got, saved), "the Data Window survives the reload (%r, saved %r)" % (got, saved))

        section("No settings node")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the reloaded scene view shows the scene (%r)" % (prop("natronSceneError"),))
        loaded_settings.destroy()
        ok = yield ("until", lambda: NO_SETTINGS_TIP in tip(), POLL_TIMEOUT_S)
        check(ok, "with no USDRenderSettings node the tool's tooltip says to add one (%r)" % (tip(),))
        check(bool(loaded_viewer.getParam(KNOB).get()), "Enable Render Region stays on, shown disabled")
        yield ("sleep", SETTLE_MS)
        shot("scene_render_region_no_settings.png")
        loaded_viewer.getParam(KNOB).set(False)
        ok = yield ("until", lambda: button_is(checked=False, enabled=False), POLL_TIMEOUT_S)
        check(ok, "with no USDRenderSettings node and the region off, the Render Region button is disabled (%r)"
              % (tip(),))

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
