"""A GUI test of turning a lit shader view's lights by dragging in the viewer. It is driven by
Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1167-gui/light-drag GUI_TEST_TIMEOUT=600 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_light_drag.py <AppImage or build/fast/App/Natron>'

The builder's own Viewer shows an open_pbr_surface on the Shader Ball, in Storm and then in Cycles.
A plain left drag of 200 px right and 80 px down across the viewer must set Light Rotation to 100 and
Light Tilt to 40, change the picture while it runs, and keep every main-thread gap under 100 ms
(on software GL, LIBGL_ALWAYS_SOFTWARE=1 or GUI_TEST_ALLOW_SOFTWARE_GL=1, the Storm gap is only
reported, because the window's buffer swap queues behind Storm's passes in the software rasteriser;
a lit Storm frame takes seconds there, so the drag need not show one). Once
settled the picture must match a fresh render of the same values, made by switching the Shape away
and back, which rebuilds the scene. One undo puts both knobs back to 0, and a double-click on the
viewer resets them after they are set by hand, and the drag must not open again from the
double-click's own press. A drag whose release is lost (a move with no button held, focus out, a
leave or Escape) must end there: later moves leave both knobs alone. The same drag over an
unlit MaterialX checkerboard leaves both knobs alone.

Shots: shader_view_light_drag_before_<renderer>.png and shader_view_light_drag_rotated_<renderer>.png.
Timings: shader_view_light_drag_timings.json.
"""
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

WATCHDOG_S = 580
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 30.0
POLL_TIMEOUT_S = 20.0
RENDER_TIMEOUT_S = 60.0
# The surface's first picture compiles its shader, which takes a minute on a software GL.
FIRST_RENDER_TIMEOUT_S = 120.0
SURFACE = "mtlx_open_pbr_surface"
CHECKER = "mtlx_checkerboard"
SPHERE, BALL = 1, 2
STORM, CYCLES = 0, 1
RENDERER_NAMES = {STORM: "storm", CYCLES: "cycles"}
RESOLUTION_512 = 0
SAMPLES = 4
DRAG_DX, DRAG_DY = 200, 80
DEGREES_PER_PIXEL = 0.5
VALUE_SLACK = 1e-6
DRAG_S = 2.0
AFTER_DRAG_S = 1.0
MOVE_MS = 16
HEARTBEAT_MS = 5
GRAB_MS = 100
STALL_LIMIT_MS = 100.0
SOFTWARE_GL_VARIABLE = next((v for v in ("LIBGL_ALWAYS_SOFTWARE", "GUI_TEST_ALLOW_SOFTWARE_GL")
                             if os.environ.get(v) == "1"), None)
MIN_DRAG_FRAMES = {STORM: 2, CYCLES: 1}
# One lit Shader Ball frame takes Storm 1.5 to 3 s on llvmpipe, as long as the drag and its second
# after; a material edit costs it the same.
SOFTWARE_STORM_MIN_DRAG_FRAMES = 0
MATCH_TOLERANCE = 10
# Reads 50 ms apart: a progressive render must hold for half a second to count as settled.
SETTLED_READS = 10
GREY_SLACK = 4
INPUT_HOLD_READS = 20
GRID = 7
ROTATION = "lightRotation"
TILT = "lightTilt"

try:
    import NatronEngine
    import shiboken6
    from PySide6.QtCore import QEvent, QPointF, Qt, QTimer
    from PySide6.QtGui import QColor, QFocusEvent, QGuiApplication, QKeyEvent, QMouseEvent
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import check, report, require
    import port_graph_util as pg
    import shader_graph_util as sg

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _kept = []
    timings = []

    def address(w):
        return shiboken6.getCppPointer(w)[0]

    def show_tab(app, tab):
        """Makes tab the current tab of its pane."""
        if tab.isVisible():
            return True
        target = address(tab)
        for i in range(1, sg.MAX_PANES + 1):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            _kept.append(pane)
            for t in range(pane.count()):
                pane.setCurrentIndex(t)
                QApplication.processEvents()
                current = pane.currentWidget()
                if current is not None and address(current) == target:
                    return True
        return False

    def viewer_tab_of(app, builder, viewer):
        """The viewer tab of the builder's Viewer, or None while no pane holds it."""
        label = "%s/%s" % (builder.getLabel(), viewer.getLabel())
        for i in range(1, sg.MAX_PANES + 1):
            pane = app.getTabWidget("pane%d" % i)
            if pane is None:
                continue
            _kept.append(pane)
            for t in range(pane.count()):
                if pane.getTabLabel(t) == label:
                    pane.setCurrentIndex(t)
                    QApplication.processEvents()
                    tab = pane.currentWidget()
                    if tab is not None:
                        _kept.append(tab)
                    return tab
        return None

    def gl_of(tab):
        found = [w for w in tab.findChildren(QWidget) if gt.class_name(w) == "ViewerGL"]
        return found[0] if found else None

    def picture(tab):
        """The colours of a grid of screen pixels over the viewer, from a screen grab of its area: a
        widget grab of the GL viewer can come out blank under llvmpipe."""
        gl = gl_of(tab)
        if gl is None or not gl.isVisible():
            return None
        origin = gl.mapToGlobal(gl.rect().topLeft())
        w, h = gl.width(), gl.height()
        image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), w, h).toImage()
        if image.isNull():
            return None
        colours = []
        for j in range(GRID):
            for i in range(GRID):
                c = QColor(image.pixel(w * (i + 1) // (GRID + 1), h * (j + 1) // (GRID + 1)))
                colours.append((c.red(), c.green(), c.blue()))
        return tuple(colours)

    def difference(a, b):
        if a is None or b is None:
            return 255
        return max(abs(x - y) for pa, pb in zip(a, b) for x, y in zip(pa, pb))

    def patterned(colours):
        return colours is not None and len(set(colours)) > 1

    def checkered(colours):
        return patterned(colours) and all(max(c) - min(c) <= GREY_SLACK for c in colours)

    def settled_picture(tab, reads=SETTLED_READS):
        """A picture that held for reads reads in a row. A generator for gt.run()."""
        last = [None]
        held = [None]
        count = [0]

        def steady():
            QApplication.processEvents()
            now = picture(tab)
            if now is not None and now == last[0]:
                count[0] += 1
                if count[0] >= reads:
                    held[0] = now
                    return True
                return False
            count[0] = 0
            last[0] = now
            return False

        yield ("sleep", SETTLE_MS)
        ok = yield ("until", steady, RENDER_TIMEOUT_S)
        return held[0] if ok else last[0]

    def param(viewer, name):
        p = viewer.getParam(name)
        require(p is not None, "the Viewer has the parameter " + name)
        return p

    def lights(viewer):
        return (param(viewer, ROTATION).getValue(), param(viewer, TILT).getValue())

    def near(got, wanted):
        return all(abs(g - w) <= VALUE_SLACK for g, w in zip(got, wanted))

    def show_input(viewer, index):
        """Makes input index the Viewer's A input and waits until it holds. A generator for gt.run()."""
        knob = param(viewer, "aInput")
        held = [0]

        def holds():
            if knob.getValue() != index:
                knob.setValue(index)
                held[0] = 0
                return False
            held[0] += 1
            return held[0] >= INPUT_HOLD_READS

        ok = yield ("until", holds, POLL_TIMEOUT_S)
        check(ok, "the Viewer's A input stays on input %d" % (index + 1))

    def mouse(widget, kind, x, y, button, buttons):
        p = QPointF(x, y)
        QApplication.sendEvent(widget, QMouseEvent(kind, p, QPointF(widget.mapToGlobal(p)), button, buttons, Qt.NoModifier))

    def edit_menu_action(prefix):
        win = sg.main_window()
        if win is None or win.menuBar() is None:
            return None
        for act in win.menuBar().actions():
            menu = gt.menu_of(act)
            if menu is not None and act.text().lower().startswith("edit"):
                for a in menu.actions():
                    if a.text().lower().startswith(prefix):
                        return a
        return None

    def drag(tab, name, renderer=None):
        """Drags DRAG_DX right and DRAG_DY down across the viewer over DRAG_S, a move every MOVE_MS,
        timing the main thread's gaps and sampling the picture. A generator for gt.run(); returns
        the drag's record."""
        gl = gl_of(tab)
        require(gl is not None, "%s: the viewer tab has its GL view" % name)
        x0, y0 = gl.width() * 0.3, gl.height() * 0.3
        beat = {"last": None, "gaps": [], "pictures": [], "moves": 0}

        def tick():
            now = time.perf_counter()
            if beat["last"] is not None:
                beat["gaps"].append((now - beat["last"]) * 1000.0)
            beat["last"] = now

        def grab():
            tick()
            shown = picture(tab)
            if shown is not None:
                beat["pictures"].append(shown)
            # The grab is the test's own work on the main thread, not the application's.
            beat["last"] = time.perf_counter()

        path = {"start": None}

        def move():
            t = min(1.0, (time.perf_counter() - path["start"]) / DRAG_S)
            mouse(gl, QEvent.MouseMove, x0 + DRAG_DX * t, y0 + DRAG_DY * t, Qt.NoButton, Qt.LeftButton)
            beat["moves"] += 1

        heartbeat, grabber, mover = QTimer(), QTimer(), QTimer()
        for timer, interval, call in ((heartbeat, HEARTBEAT_MS, tick), (grabber, GRAB_MS, grab), (mover, MOVE_MS, move)):
            timer.setInterval(interval)
            timer.timeout.connect(call)
        _kept.extend((heartbeat, grabber, mover))
        heartbeat.start()
        mouse(gl, QEvent.MouseMove, x0, y0, Qt.NoButton, Qt.NoButton)
        mouse(gl, QEvent.MouseButtonPress, x0, y0, Qt.LeftButton, Qt.LeftButton)
        path["start"] = time.perf_counter()
        grabber.start()
        mover.start()
        yield ("sleep", int(DRAG_S * 1000))
        mover.stop()
        mouse(gl, QEvent.MouseMove, x0 + DRAG_DX, y0 + DRAG_DY, Qt.NoButton, Qt.LeftButton)
        mouse(gl, QEvent.MouseButtonRelease, x0 + DRAG_DX, y0 + DRAG_DY, Qt.LeftButton, Qt.NoButton)
        yield ("sleep", int(AFTER_DRAG_S * 1000))
        grabber.stop()
        heartbeat.stop()
        gaps = beat["gaps"]
        return {"phase": name, "renderer": RENDERER_NAMES.get(renderer), "ticks": len(gaps), "moves": beat["moves"],
                "maxGapMs": round(max(gaps) if gaps else 0.0, 1),
                "meanGapMs": round(sum(gaps) / len(gaps), 2) if gaps else None,
                "pictures": beat["pictures"]}

    def lit_phase(tab, viewer, renderer):
        """Drags a lit Shader Ball's lights, then checks the settled picture, the undo and the
        double-click. A generator for gt.run()."""
        name = RENDERER_NAMES[renderer]
        gt.section(name)
        soft_storm = renderer == STORM and SOFTWARE_GL_VARIABLE is not None
        min_frames = SOFTWARE_STORM_MIN_DRAG_FRAMES if soft_storm else MIN_DRAG_FRAMES[renderer]
        if soft_storm:
            report("NOTE %s: software GL (%s=1), so the main-thread gaps are reported, not required" % (name, SOFTWARE_GL_VARIABLE))
            report("NOTE %s: software GL (%s=1), so the drag needs %d new Storm pictures, not %d"
                   % (name, SOFTWARE_GL_VARIABLE, min_frames, MIN_DRAG_FRAMES[renderer]))
        param(viewer, ROTATION).setValue(0.0)
        param(viewer, TILT).setValue(0.0)
        held = picture(tab)
        param(viewer, "renderer").setValue(renderer)
        yield ("until", lambda: picture(tab) != held, FIRST_RENDER_TIMEOUT_S)
        before = yield from settled_picture(tab)
        require(patterned(before), "%s: the viewer shows the lit Shader Ball before the drag" % name)
        gt.shot("shader_view_light_drag_before_%s.png" % name)

        record = yield from drag(tab, name, renderer)
        pictures = record.pop("pictures")
        frames = len(set(p for p in pictures if p != before))
        record["framesDuringDrag"] = frames
        got = lights(viewer)
        wanted = (DEGREES_PER_PIXEL * DRAG_DX, DEGREES_PER_PIXEL * DRAG_DY)
        record["finalLights"] = got
        check(near(got, wanted), "%s: the drag sets Light Rotation and Light Tilt to %r (%r)" % (name, wanted, got))
        if soft_storm:
            report("NOTE %s: main-thread gaps max %.1f ms over %d ticks" % (name, record["maxGapMs"], record["ticks"]))
        else:
            check(record["ticks"] > 0 and record["maxGapMs"] < STALL_LIMIT_MS,
                  "%s: every main-thread gap is under %d ms (max %.1f ms, %d ticks)" % (name, STALL_LIMIT_MS, record["maxGapMs"], record["ticks"]))
        check(frames >= min_frames, "%s: the viewer shows %d new pictures during the drag (want %d)" % (name, frames, min_frames))
        # A picture holds through the settle's reads while a slow render runs, so the settle would
        # take the pre-drag picture as the settled one.
        yield ("until", lambda: difference(picture(tab), before) > MATCH_TOLERANCE, RENDER_TIMEOUT_S)
        rotated = yield from settled_picture(tab)
        record["afterDragMaxDiff"] = difference(before, rotated)
        check(record["afterDragMaxDiff"] > MATCH_TOLERANCE, "%s: turning the lights changes the settled picture (by %d)"
              % (name, record["afterDragMaxDiff"]))
        gt.shot("shader_view_light_drag_rotated_%s.png" % name)

        # Switching the Shape away and back rebuilds the scene from the knobs alone.
        param(viewer, "shape").setValue(SPHERE)
        yield ("until", lambda: difference(picture(tab), rotated) > MATCH_TOLERANCE, RENDER_TIMEOUT_S)
        yield from settled_picture(tab)
        param(viewer, "shape").setValue(BALL)
        yield ("until", lambda: difference(picture(tab), rotated) <= MATCH_TOLERANCE, FIRST_RENDER_TIMEOUT_S)
        fresh = yield from settled_picture(tab)
        record["freshMaxDiff"] = difference(fresh, rotated)
        check(record["freshMaxDiff"] <= MATCH_TOLERANCE, "%s: the dragged picture matches a fresh render of %r (max channel difference %d)"
              % (name, got, record["freshMaxDiff"]))

        undo = edit_menu_action("undo")
        require(undo is not None and undo.isEnabled(), "%s: an enabled Undo action is in the Edit menu" % name)
        report("NOTE %s: %s" % (name, undo.text()))
        undo.trigger()
        QApplication.processEvents()
        ok = yield ("until", lambda: near(lights(viewer), (0.0, 0.0)), POLL_TIMEOUT_S)
        check(ok, "%s: one undo puts Light Rotation and Light Tilt back to 0 (%r)" % (name, lights(viewer)))

        param(viewer, ROTATION).setValue(30.0)
        param(viewer, TILT).setValue(20.0)
        yield ("sleep", SETTLE_MS)
        gl = gl_of(tab)
        centre = QPointF(gl.width() / 2.0, gl.height() / 2.0)
        cx, cy = centre.x(), centre.y()
        mouse(gl, QEvent.MouseButtonPress, cx, cy, Qt.LeftButton, Qt.LeftButton)
        mouse(gl, QEvent.MouseButtonRelease, cx, cy, Qt.LeftButton, Qt.NoButton)
        mouse(gl, QEvent.MouseButtonDblClick, cx, cy, Qt.LeftButton, Qt.LeftButton)
        mouse(gl, QEvent.MouseMove, cx + 6, cy + 4, Qt.NoButton, Qt.LeftButton)
        mouse(gl, QEvent.MouseButtonRelease, cx + 6, cy + 4, Qt.LeftButton, Qt.NoButton)
        ok = yield ("until", lambda: near(lights(viewer), (0.0, 0.0)), POLL_TIMEOUT_S)
        check(ok, "%s: a double-click on the viewer resets Light Rotation and Light Tilt (%r)" % (name, lights(viewer)))
        yield ("sleep", SETTLE_MS)
        check(near(lights(viewer), (0.0, 0.0)), "%s: a move before the double-click's release does not turn the lights again (%r)"
              % (name, lights(viewer)))
        yield from settled_picture(tab)
        return record

    def lost_release_phase(tab, viewer):
        """Starts a drag, loses its release each way, and checks that later moves leave the lights
        alone. A generator for gt.run()."""
        gt.section("lost release")
        gl = gl_of(tab)
        require(gl is not None, "lost release: the viewer tab has its GL view")
        x0, y0 = gl.width() * 0.3, gl.height() * 0.3
        step = (20, 10)
        turned = (DEGREES_PER_PIXEL * step[0], DEGREES_PER_PIXEL * step[1])

        def buttonless(widget):
            mouse(widget, QEvent.MouseMove, x0 + step[0] + 1, y0 + step[1] + 1, Qt.NoButton, Qt.NoButton)

        def focus_out(widget):
            QApplication.sendEvent(widget, QFocusEvent(QEvent.FocusOut, Qt.ActiveWindowFocusReason))

        def leave(widget):
            QApplication.sendEvent(widget, QEvent(QEvent.Leave))

        def escape(widget):
            QApplication.sendEvent(widget, QKeyEvent(QEvent.KeyPress, Qt.Key_Escape, Qt.NoModifier))

        for label, lose in (("a buttonless move", buttonless), ("focus out", focus_out), ("a leave", leave),
                            ("Escape", escape)):
            param(viewer, ROTATION).setValue(0.0)
            param(viewer, TILT).setValue(0.0)
            yield ("sleep", SETTLE_MS)
            mouse(gl, QEvent.MouseMove, x0, y0, Qt.NoButton, Qt.NoButton)
            mouse(gl, QEvent.MouseButtonPress, x0, y0, Qt.LeftButton, Qt.LeftButton)
            mouse(gl, QEvent.MouseMove, x0 + step[0], y0 + step[1], Qt.NoButton, Qt.LeftButton)
            check(near(lights(viewer), turned), "lost release, %s: the drag turns the lights to %r (%r)" % (label, turned, lights(viewer)))
            lose(gl)
            mouse(gl, QEvent.MouseMove, x0 + 3 * step[0], y0 + 3 * step[1], Qt.NoButton, Qt.NoButton)
            mouse(gl, QEvent.MouseMove, x0 + 5 * step[0], y0 + 5 * step[1], Qt.NoButton, Qt.LeftButton)
            yield ("sleep", SETTLE_MS)
            check(near(lights(viewer), turned), "lost release, %s: later moves leave the lights at %r (%r)" % (label, turned, lights(viewer)))
            mouse(gl, QEvent.MouseButtonRelease, x0 + 5 * step[0], y0 + 5 * step[1], Qt.LeftButton, Qt.NoButton)
        param(viewer, ROTATION).setValue(0.0)
        param(viewer, TILT).setValue(0.0)

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")

        gt.section("build")
        for pid in (SURFACE, CHECKER):
            require(pid in [str(p) for p in NatronEngine.natron.getPluginIDs()], "the plug-in %s is registered" % pid)
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        _kept.append(graph)
        surface = sg.create(app, SURFACE, 0, 200, builder)
        checker = sg.create(app, CHECKER, 0, 400, builder)
        viewers = [n for n in builder.getChildren() if n.getPluginID().endswith("Viewer")]
        require(len(viewers) == 1, "the builder holds its own Viewer")
        viewer = viewers[0]
        ok = yield ("until", lambda: viewer_tab_of(app, builder, viewer) is not None, POLL_TIMEOUT_S)
        require(ok, "the open graph's Viewer has a viewer tab")
        tab = viewer_tab_of(app, builder, viewer)
        for index, node in enumerate((surface, checker)):
            require(sg.view(viewer, node, index), "the Viewer takes %s on input %d" % (node.getPluginID(), index + 1))
        require(show_tab(app, tab), "the builder's viewer tab is shown")
        param(viewer, "resolution").setValue(RESOLUTION_512)
        param(viewer, "samples").setValue(SAMPLES)
        param(viewer, "shape").setValue(BALL)
        yield from show_input(viewer, 0)

        for renderer in (STORM, CYCLES):
            record = yield from lit_phase(tab, viewer, renderer)
            timings.append(record)
            with open(os.path.join(gt.OUT, "shader_view_light_drag_timings.json"), "w") as f:
                json.dump(timings, f, indent=2)

        param(viewer, "renderer").setValue(STORM)
        yield from lost_release_phase(tab, viewer)

        gt.section("pattern")
        yield from show_input(viewer, 1)
        ok = yield ("until", lambda: checkered(picture(tab)), FIRST_RENDER_TIMEOUT_S)
        check(ok, "the viewer shows the checkerboard")
        yield from settled_picture(tab)
        record = yield from drag(tab, "pattern")
        record.pop("pictures")
        report("NOTE pattern: %r" % (record,))
        check(near(lights(viewer), (0.0, 0.0)), "a drag over an unlit pattern leaves Light Rotation and Light Tilt alone (%r)"
              % (lights(viewer),))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
