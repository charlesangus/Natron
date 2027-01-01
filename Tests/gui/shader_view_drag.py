"""A GUI test of dragging a shader node's knob while a Viewer inside a USDMaterialBuilder shows the
material downstream of it. It is driven by Tests/gui/run-gui-test.sh (1920x1080), not ctest.

Usage (natron-dev container; see Tests/gui/run-gui-test.sh):
    docker exec natron-dev bash -c 'cd /home/bosley/git/Natron && \
        NATRON_GUI_TEST_OUT=build/m1084-gui/drag GUI_TEST_TIMEOUT=600 \
        Tests/gui/run-gui-test.sh Tests/gui/shader_view_drag.py <AppImage or build/fast/App/Natron>'

A MaterialX noise2d feeds an open_pbr_surface's base_weight; the builder's own Viewer shows the surface.
The noise's amplitude slider is dragged with mouse events for two seconds, in Storm and in Cycles,
first with no 3D view of the material and then with the root Viewer showing a card the material is
assigned to. A 5 ms timer measures the main thread's gaps through each drag and a second after it;
each must stay under 100 ms, except that the Storm phases get 250 ms on software GL (LIBGL_ALWAYS_SOFTWARE=1
or GUI_TEST_ALLOW_SOFTWARE_GL=1), where Storm's swatch render and the window compositor share one rasterizer
queue. The builder's viewer picture must change during the drag, and once
settled must match a fresh render of the final value, made by swapping in a new noise node with that
amplitude, which rebuilds the shader view's scene.

Timings: shader_view_drag_timings.json.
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
RENDER_TIMEOUT_S = 30.0
# The surface's first picture compiles its shader, which takes a minute on a software GL.
FIRST_RENDER_TIMEOUT_S = 120.0
NOISE = "mtlx_noise2d"
SURFACE = "mtlx_open_pbr_surface"
DRAGGED = "amplitude"
DRAGGED_LABEL = "Amplitude"
DRAGGED_RANGE = (0.0, 2.0)
SLIDER_ROW_SLACK_PX = 24
SURFACE_PORT = "base_weight"
TERMINAL = "mtlx_surface"
HEADLIGHT = 2
STORM, CYCLES = 0, 1
RESOLUTION_512 = 0
SAMPLES = 4
DRAG_S = 2.0
AFTER_DRAG_S = 1.0
MOVE_MS = 16
HEARTBEAT_MS = 5
GRAB_MS = 100
STALL_LIMIT_MS = 100.0
SOFTWARE_STORM_STALL_LIMIT_MS = 250.0
SOFTWARE_GL_VARIABLE = next((v for v in ("LIBGL_ALWAYS_SOFTWARE", "GUI_TEST_ALLOW_SOFTWARE_GL")
                             if os.environ.get(v) == "1"), None)
MIN_DRAG_FRAMES = {STORM: 2, CYCLES: 1}
MATCH_TOLERANCE = 10
# Reads 50 ms apart: a progressive render must hold for half a second to count as settled.
SETTLED_READS = 10
# The edit that ends the drag waits behind the frame in flight, which a 3D view's Storm slows.
LAST_SETTLED_READS = 40
GRID = 7

try:
    import NatronEngine
    import shiboken6
    from PySide6.QtCore import SIGNAL, QEvent, QMetaObject, QObject, QPointF, Qt, QTimer
    from PySide6.QtGui import QColor, QGuiApplication, QMouseEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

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

    def viewer_tabs():
        return gt.widgets_of("ViewerTab")

    def ancestor_of_class(w, name):
        while w is not None and gt.class_name(w) != name:
            w = w.parentWidget()
        return w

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

    def label_texts(tab):
        texts = []
        for w in tab.findChildren(QLabel):
            try:
                texts.append(str(w.text()))
            except RuntimeError:
                continue
        return " ".join(texts)

    def shows_512(tab):
        """Whether the viewer shows a 512 render with more than one colour in it."""
        shown = picture(tab)
        return "0 0 512 512" in label_texts(tab) and shown is not None and len(set(shown)) > 1

    def frames_swatch(tab):
        """Whether the viewer's format is the swatch's: the viewer fits its format, so only then does
        the picture's grid sample the swatch rather than the empty frame around it."""
        return "512x512" in label_texts(tab)

    def scene_view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def scene_drawn():
        v = scene_view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def panel_of(node):
        label = node.getLabel()
        for p in gt.widgets_of("NodeSettingsPanel"):
            try:
                if p.isVisible() and any(gt.class_name(le) == "LineEdit" and le.text() == label for le in p.findChildren(QLineEdit)):
                    return p
            except RuntimeError:
                continue
        return None

    def open_panel(graph, node):
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(node, True)
        QApplication.processEvents()
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_of(node) is not None, POLL_TIMEOUT_S)
        return ok

    def slider_of(panel):
        """The visible slider on the row of the dragged knob's label."""
        sliders = [w for w in panel.findChildren(QWidget) if gt.class_name(w) == "ScaleSliderQWidget" and w.isVisible()]
        labels = [w for w in panel.findChildren(QLabel) if w.isVisible() and str(w.text()).rstrip(":").strip().lower() == DRAGGED_LABEL.lower()]
        best = None
        for label in labels:
            y = label.mapToGlobal(label.rect().center()).y()
            for s in sliders:
                gap = abs(s.mapToGlobal(s.rect().center()).y() - y)
                if gap <= SLIDER_ROW_SLACK_PX and (best is None or gap < best[0]):
                    best = (gap, s)
        if best is not None:
            return best[1]
        return sliders[0] if len(sliders) == 1 else None

    def mouse(widget, kind, x, button, buttons):
        p = QPointF(x, widget.height() / 2.0)
        QApplication.sendEvent(widget, QMouseEvent(kind, p, QPointF(widget.mapToGlobal(p)), button, buttons, Qt.NoModifier))

    class PaintLog(QObject):
        """Every widget paint in the application, as (time, class name, widget address): a viewer's
        frameSwapped fires on every composition of its window, whichever widget asked for it."""

        def __init__(self):
            super().__init__()
            self.paints = []

        def eventFilter(self, obj, event):
            if event.type() == QEvent.Paint and obj.isWidgetType():
                self.paints.append((time.perf_counter(), class_name_of(obj), address(obj)))
            return False

    def class_name_of(obj):
        try:
            return gt.class_name(obj)
        except RuntimeError:
            return None

    def drag_phase(name, renderer, with_3d, tab, slider, knob):
        """Drags the slider for DRAG_S with a move every MOVE_MS, timing the main thread's gaps
        and sampling the viewer's picture. A generator for gt.run(); returns the phase's record."""
        gt.section(name)
        soft_storm = renderer == STORM and SOFTWARE_GL_VARIABLE is not None
        limit_ms = SOFTWARE_STORM_STALL_LIMIT_MS if soft_storm else STALL_LIMIT_MS
        limit_why = " on software GL" if soft_storm else ""
        if soft_storm:
            report("NOTE %s: software GL (%s=1), so the Storm stall limit is %d ms" % (name, SOFTWARE_GL_VARIABLE, limit_ms))
        # A render started before the drag is kept through it, so the drag waits until an edit shows.
        held = picture(tab)
        start = knob.get()
        knob.set(start + 0.5 if start < 1.0 else start - 0.5)
        ok = yield ("until", lambda: picture(tab) != held, FIRST_RENDER_TIMEOUT_S)
        if not ok:
            gt.shot("shader_view_drag_no_edit_%s.png" % name.replace(" ", "_"))
        require(ok,"%s: the viewer shows an edit of %s before the drag" % (name, DRAGGED))
        yield from settled_picture(tab)
        held = picture(tab)
        knob.set(start)
        yield ("until", lambda: picture(tab) != held, RENDER_TIMEOUT_S)
        before = yield from settled_picture(tab)
        require(before is not None and len(set(before)) > 1, "%s: the viewer shows the material before the drag" % name)
        view = scene_view() if with_3d else None
        beat = {"last": None, "gaps": [], "pictures": [], "moves": 0, "syncs": set(), "storm": {},
                "moveCalls": [], "swaps": [], "pictureChanges": [], "formats": [], "release": None}
        gl = gl_of(tab)

        def swapped():
            beat["swaps"].append(time.perf_counter())

        swaps_watched = False
        try:
            QObject.connect(gl, SIGNAL("frameSwapped()"), swapped)
            _kept.append(swapped)
            swaps_watched = True
        except Exception as e:
            report("NOTE %s: no frameSwapped signal on the viewer: %s" % (name, e))
        format_label = [None]
        for w in tab.findChildren(QLabel):
            try:
                if "512x512" in str(w.text()):
                    format_label[0] = w
                    break
            except RuntimeError:
                continue

        def watch_format(now):
            w = format_label[0]
            if w is None:
                return
            try:
                text = str(w.text())
            except RuntimeError:
                format_label[0] = None
                return
            if not beat["formats"] or beat["formats"][-1][1] != text:
                beat["formats"].append((now, text))

        def storm_frames():
            if view is None:
                return
            for f in (view.property("natronSceneStormFrames") or []):
                beat["storm"][float(f[0])] = float(f[1])

        def gap_until(now):
            if beat["last"] is not None:
                beat["gaps"].append((beat["last_wall"], time.time() * 1000.0, (now - beat["last"]) * 1000.0,
                                     beat["last"], now))

        def tick():
            now = time.perf_counter()
            gap_until(now)
            beat["last"] = now
            beat["last_wall"] = time.time() * 1000.0
            storm_frames()
            watch_format(now)
            if view is not None:
                beat["syncs"].add(int(view.property("natronSceneSyncedAtMs") or 0))

        def grab():
            at = time.perf_counter()
            gap_until(at)
            shown = picture(tab)
            if shown is not None:
                if not beat["pictures"] or beat["pictures"][-1] != shown:
                    beat["pictureChanges"].append(at)
                beat["pictures"].append(shown)
            # The grab is the test's own work on the main thread, not the application's.
            beat["last"] = time.perf_counter()
            beat["last_wall"] = time.time() * 1000.0

        width = float(slider.width())
        path = {"start": None, "furthest": 0.0}

        def move():
            elapsed = time.perf_counter() - path["start"]
            if elapsed >= DRAG_S:
                return
            half = DRAG_S / 2.0
            t = elapsed / half if elapsed < half else 2.0 - elapsed / half
            called = time.perf_counter()
            mouse(slider, QEvent.MouseMove, width * (0.15 + 0.7 * t), Qt.NoButton, Qt.LeftButton)
            beat["moveCalls"].append((called, time.perf_counter()))
            beat["moves"] += 1
            path["furthest"] = max(path["furthest"], abs(knob.get() - start_value))

        heartbeat, grabber, mover = QTimer(), QTimer(), QTimer()
        for timer, interval, call in ((heartbeat, HEARTBEAT_MS, tick), (grabber, GRAB_MS, grab), (mover, MOVE_MS, move)):
            timer.setInterval(interval)
            timer.timeout.connect(call)
        start_value = knob.get()
        paint_log = PaintLog()
        _kept.append(paint_log)
        QApplication.instance().installEventFilter(paint_log)
        heartbeat.start()
        mouse(slider, QEvent.MouseMove, width * 0.15, Qt.NoButton, Qt.NoButton)
        mouse(slider, QEvent.MouseButtonPress, width * 0.15, Qt.LeftButton, Qt.LeftButton)
        path["start"] = time.perf_counter()
        grabber.start()
        mover.start()
        yield ("sleep", int(DRAG_S * 1000))
        mover.stop()
        released = time.perf_counter()
        mouse(slider, QEvent.MouseButtonRelease, width * 0.5, Qt.LeftButton, Qt.NoButton)
        beat["release"] = (released, time.perf_counter())
        yield ("sleep", int(AFTER_DRAG_S * 1000))
        grabber.stop()
        heartbeat.stop()
        QApplication.instance().removeEventFilter(paint_log)
        gl_address = address(gl) if gl is not None else None
        storm_frames()
        if swaps_watched:
            try:
                QObject.disconnect(gl, SIGNAL("frameSwapped()"), swapped)
            except Exception:
                pass

        def without_storm(begin, end, gap):
            # Software GL paints the 3D view's Storm frames on the main thread; the scene view's
            # own frame log says how long each ran, which is not time the shader view held.
            overlaps = [min(end, at + ms) - max(begin, at) for at, ms in beat["storm"].items()]
            return max(0.0, gap - sum(ms for ms in overlaps if ms > 0.0))

        raw = [g[2] for g in beat["gaps"]]
        kept = [without_storm(g[0], g[1], g[2]) for g in beat["gaps"]]

        def since_drag(t):
            return None if t is None else round((t - path["start"]) * 1000.0, 1)

        def last_before(times, t):
            earlier = [x for x in times if x <= t]
            return earlier[-1] if earlier else None

        def paint_counts(paints):
            counts = {}
            for _, cls, _ in paints:
                counts[cls] = counts.get(cls, 0) + 1
            return sorted(counts.items(), key=lambda kv: -kv[1])

        def stall_of(gap, kept_ms):
            """What the main thread was doing around one over-limit gap, in ms from the press that
            starts the drag: a slider move that ran long is the edit's own synchronous work, a
            buffer swap inside the gap is a composition of the viewer's window that ran long, and the
            paints in the gap say which widgets asked for it."""
            begin, end = gap[3], gap[4]
            calls = [(c, r) for c, r in beat["moveCalls"] if r > begin and c < end]
            if beat["release"] is not None:
                c, r = beat["release"]
                if r > begin and c < end:
                    calls.append((c, r))
            swaps_in = [s for s in beat["swaps"] if begin < s <= end]
            last_swap = last_before(beat["swaps"], begin)
            last_change = last_before(beat["pictureChanges"], begin)
            painted = [p for p in paint_log.paints if begin < p[0] <= end]
            return {
                "startMs": since_drag(begin), "endMs": since_drag(end),
                "gapMs": round(gap[2], 1), "keptMs": round(kept_ms, 1),
                "afterRelease": beat["release"] is not None and begin >= beat["release"][0],
                "sliderEventsInGap": [(since_drag(c), round((r - c) * 1000.0, 1)) for c, r in calls],
                "swapsInGap": [since_drag(s) for s in swaps_in],
                "swapsBefore": len([s for s in beat["swaps"] if s <= begin]),
                "lastSwapBeforeMs": since_drag(last_swap),
                "lastPictureChangeBeforeMs": since_drag(last_change),
                "formatSeen": [(since_drag(t), text) for t, text in beat["formats"] if t <= end][-1:],
                "formatChangedNear": any(begin - 0.5 <= t <= end + 0.5 for t, _ in beat["formats"][1:]),
                "viewerPaintsInGap": len([p for p in painted if p[2] == gl_address]),
                "paintsInGap": paint_counts(painted),
            }

        stalls = [stall_of(g, k) for g, k in zip(beat["gaps"], kept) if k >= limit_ms]
        for s in stalls:
            report("NOTE %s: main-thread gap of %.1f ms (%.1f kept) from %.1f ms after the press%s; slider events "
                   "in it %r; swaps in it %r, %d before, last at %r; last picture change at %r; format %r, "
                   "changed near it: %s; viewer paints in it %d; widget paints in it %r"
                   % (name, s["gapMs"], s["keptMs"], s["startMs"], " (after the release)" if s["afterRelease"] else "",
                      s["sliderEventsInGap"], s["swapsInGap"], s["swapsBefore"], s["lastSwapBeforeMs"],
                      s["lastPictureChangeBeforeMs"], s["formatSeen"], s["formatChangedNear"],
                      s["viewerPaintsInGap"], s["paintsInGap"]))
        frames = len(set(p for p in beat["pictures"] if p != before))
        final_value = knob.get()
        record = {
            "phase": name, "renderer": "Storm" if renderer == STORM else "Cycles", "with3dView": with_3d,
            "ticks": len(raw), "maxGapMs": round(max(kept) if kept else 0.0, 1),
            "rawMaxGapMs": round(max(raw) if raw else 0.0, 1),
            "gapsOverLimit": len([g for g in kept if g >= limit_ms]),
            "meanGapMs": round(sum(raw) / len(raw), 2) if raw else None,
            "moves": beat["moves"], "framesDuringDrag": frames, "sceneViewSyncs": len(beat["syncs"]) if with_3d else None,
            "startValue": start_value, "finalValue": final_value, "furthestMove": path["furthest"],
            "viewerSwaps": len(beat["swaps"]) if swaps_watched else None,
            "longestSliderEventMs": round(max([(r - c) * 1000.0 for c, r in beat["moveCalls"]] or [0.0]), 1),
            "formatsSeen": [(since_drag(t), text) for t, text in beat["formats"]],
            "viewerPaints": len([p for p in paint_log.paints if p[2] == gl_address]),
            "viewerPaintsAfterRelease": len([p for p in paint_log.paints
                                             if p[2] == gl_address and beat["release"] and p[0] >= beat["release"][0]]),
            "paintsByWidget": paint_counts(paint_log.paints)[:12],
            "stalls": stalls,
        }
        report("NOTE %s: %r" % (name, record))
        check(record["ticks"] > 0 and record["maxGapMs"] < limit_ms,
              "%s: every main-thread gap is under %d ms%s (max %.1f ms, raw %.1f ms, %d ticks)"
              % (name, limit_ms, limit_why, record["maxGapMs"], record["rawMaxGapMs"], record["ticks"]))
        # The drag runs out and back, so it can end where it started; what counts is that it moved.
        check(path["furthest"] > 1e-3, "%s: the drag moved %s (from %g by up to %g, ending at %g)"
              % (name, DRAGGED, start_value, path["furthest"], final_value))
        check(frames >= MIN_DRAG_FRAMES[renderer], "%s: the viewer shows %d new pictures during the drag (want %d)"
              % (name, frames, MIN_DRAG_FRAMES[renderer]))
        last = yield from settled_picture(tab, LAST_SETTLED_READS)
        record["lastPicture"] = last
        record["afterDragMaxDiff"] = difference(before, last)
        report("NOTE %s: the settled picture after the drag differs from the one before by %d; pictures grabbed %d"
               % (name, record["afterDragMaxDiff"], len(beat["pictures"])))
        return record

    def reconnect(source, dest, port):
        """Connects source's out to the port of dest in place of what fed it: a scripted
        connectInput refuses an input that is connected."""
        dest.disconnectInput(sg.input_index(dest, port))
        sg.connect(source, "out", dest, port)

    def fresh_render(name, tab, builder, surface, noise, value, last, record):
        """Renders value through a new noise node, which rebuilds the scene, and checks it against the
        drag's settled picture; then puts the dragged noise back. A generator for gt.run()."""
        x, y = noise.getPosition()[0:2]
        fresh = sg.create(app, NOISE, x, y - 150, builder)
        reconnect(fresh, surface, SURFACE_PORT)
        fresh.getParam(DRAGGED).setValue(value)
        # The new node rebuilds the scene: the viewer shows black or an empty frame, then each pass,
        # for as long as the rebuild takes, so only a converged picture that holds is compared.
        yield ("until", lambda: difference(picture(tab), last) <= MATCH_TOLERANCE, FIRST_RENDER_TIMEOUT_S)
        shown = yield from settled_picture(tab)
        diff = difference(shown, last)
        record["freshMaxDiff"] = diff
        if diff > MATCH_TOLERANCE:
            report("NOTE %s: dragged %r fresh %r" % (name, last, shown))
            gt.shot("shader_view_drag_fresh_%s.png" % name.replace(" ", "_"))
        check(diff <= MATCH_TOLERANCE, "%s: the last frame matches a fresh render of %s %g (max channel difference %d)"
              % (name, DRAGGED, value, diff))
        reconnect(noise, surface, SURFACE_PORT)
        fresh.destroy()
        yield from settled_picture(tab)

    def steps():
        if app.getNode("Viewer1") is None:
            app.createNode("Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        sg.park_viewer(app)
        require(ok, "the main window is up")
        root_tabs = list(viewer_tabs())
        require(len(root_tabs) == 1, "Viewer1 has the only viewer tab (%d)" % len(root_tabs))
        root_tab = root_tabs[0]
        _kept.append(root_tab)

        gt.section("build")
        for pid in (NOISE, SURFACE):
            require(pid in [str(p) for p in NatronEngine.natron.getPluginIDs()], "the plug-in %s is registered" % pid)
        builder = sg.create(app, sg.BUILDER, 0, 0)
        yield ("sleep", SETTLE_MS)
        graph = yield from pg.show_builder(app, builder)
        _kept.append(graph)
        outputs = [n for n in builder.getChildren() if n.getPluginID() == "ShaderOutput"]
        require(len(outputs) == 1, "the builder has one Output")
        output = outputs[0]
        ox, oy = output.getPosition()[0:2]
        surface = sg.create(app, SURFACE, ox - 300, oy, builder)
        noise = sg.create(app, NOISE, ox - 600, oy, builder)
        sg.connect(noise, "out", surface, SURFACE_PORT)
        ports = list(output.getPorts())
        require(TERMINAL in ports and output.connectInput(ports.index(TERMINAL), surface), "the surface feeds the Output's %s" % TERMINAL)
        knob = noise.getParam(DRAGGED)
        require(knob is not None, "the noise has a %s knob" % DRAGGED)
        # Python sets a display minimum on user knobs only; the slider falls back to the minimum.
        knob.setMinimum(DRAGGED_RANGE[0], 0)
        knob.setDisplayMaximum(DRAGGED_RANGE[1], 0)
        require(knob.getMinimum(0) == DRAGGED_RANGE[0] and knob.getDisplayMaximum(0) == DRAGGED_RANGE[1],
                "the noise's %s ranges over %r" % (DRAGGED, DRAGGED_RANGE))

        viewers = [n for n in builder.getChildren() if n.getPluginID().endswith("Viewer")]
        require(len(viewers) == 1, "the builder holds its own Viewer")
        viewer = viewers[0]
        root_address = address(root_tab)
        ok = yield ("until", lambda: any(address(t) != root_address for t in viewer_tabs()), POLL_TIMEOUT_S)
        require(ok, "the open graph's Viewer has a viewer tab")
        tab = [t for t in viewer_tabs() if address(t) != root_address][0]
        _kept.append(tab)
        require(sg.view(viewer, surface), "the builder's Viewer shows the surface")
        viewer.getParam("resolution").setValue(RESOLUTION_512)
        viewer.getParam("samples").setValue(SAMPLES)

        home = ancestor_of_class(root_tab, "TabWidget")
        require(home is not None, "Viewer1's tab is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split Viewer1's pane")
        tab_name = "%s_%s" % (builder.getScriptName(), viewer.getScriptName())
        require(app.moveTab(tab_name, split), "move the builder's viewer tab beside Viewer1")
        split = None
        ok = yield ("until", lambda: tab.isVisible() and root_tab.isVisible(), POLL_TIMEOUT_S)
        require(ok, "the builder's viewer and Viewer1 show side by side")

        ok = yield from open_panel(graph, noise)
        require(ok, "the noise's settings panel opens")
        yield ("sleep", SETTLE_MS)
        panel = panel_of(noise)
        _kept.append(panel)
        slider = slider_of(panel)
        if slider is None:
            report("NOTE panel labels %r, slider count %d" % (
                sorted(str(w.text()) for w in panel.findChildren(QLabel) if w.isVisible()),
                len([w for w in panel.findChildren(QWidget) if gt.class_name(w) == "ScaleSliderQWidget" and w.isVisible()])))
        require(slider is not None, "the noise's panel has a %s slider" % DRAGGED)
        _kept.append(slider)
        # A drag before the first picture lands sees no new pictures.
        ok = yield ("until", lambda: shows_512(tab), FIRST_RENDER_TIMEOUT_S)
        require(ok, "the viewer shows the surface at 512")
        ok = yield ("until", lambda: frames_swatch(tab), POLL_TIMEOUT_S)
        require(ok, "the viewer's format is the 512 swatch")

        lighting = NatronEngine.natron.getSettings().getParam("viewer3DLighting")
        original_lighting = lighting.getValue() if lighting is not None else None
        for with_3d in (False, True):
            if with_3d:
                # Scene Lights, the default, draws Storm's surfaces black on a stage with no light.
                if lighting is not None:
                    lighting.setValue(HEADLIGHT)
                card = sg.create(app, "USDCard", 600, 0)
                card.getParam("primPath").setValue("/card")
                assign = sg.create(app, "USDAssignMaterial", 600, 150)
                assign.getParam("primPattern").setValue("/card")
                require(assign.connectInput(0, card) and assign.connectInput(1, builder), "the material is assigned to a card")
                root_viewer = app.getNode("Viewer1")
                require(root_viewer.connectInput(0, assign), "Viewer1 shows the card")
                ok = yield ("until", scene_drawn, RENDER_TIMEOUT_S)
                v = scene_view()
                require(ok, "the 3D view draws the card (error %r)" % (v.property("natronSceneError") if v is not None else None,))
                v = None
            for renderer in (STORM, CYCLES):
                name = "%s%s" % ("storm" if renderer == STORM else "cycles", " with 3D view" if with_3d else "")
                viewer.getParam("renderer").setValue(renderer)
                yield from settled_picture(tab)
                record = yield from drag_phase(name, renderer, with_3d, tab, slider, knob)
                last = record.pop("lastPicture")
                yield from fresh_render(name, tab, builder, surface, noise, record["finalValue"], last, record)
                timings.append(record)
                with open(os.path.join(gt.OUT, "shader_view_drag_timings.json"), "w") as f:
                    json.dump(timings, f, indent=2)
        if lighting is not None and original_lighting is not None:
            lighting.setValue(original_lighting)

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
