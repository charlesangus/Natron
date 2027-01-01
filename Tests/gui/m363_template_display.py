"""Checks the Template Display flag on geometry nodes: the node graph menu action, the ring indicator and undo.

Usage, from the repository root: Tests/gui/run-gui-test.sh Tests/gui/m363_template_display.py

Graph: two GeoPrimitive nodes, A and B, and a Blur, nothing connected.

Asserts:
  - the Template Display knob exists on the GeoPrimitive nodes and not on the Blur;
  - with A flagged and only B selected, the right-click menu's View > Template Display action is
    enabled, and triggering it leaves only B flagged and one ring drawn;
  - one undo flags A again and clears B;
  - with a third GeoPrimitive viewed and A flagged, the 3D view's natronGeoTemplateNode property is A's
    name; flagging B switches it to B's name, and unflagging B empties it;
  - with that GeoPrimitive a sphere and a one-face-a-side cube moved beside it by a GeoTransform
    flagged, the guide summary (natronGeoGuides) lists TemplateWire with the cube's 12 edges;
  - with Use Displayed Settings off for Template, Template point numbers on and the displayed ones
    off, the cube's 8 points are labelled under pointNumbersTemplate and no pointNumbers label is painted;
  - a click on the middle of each cube edge and a marquee around the cube select nothing;
  - with the GeoTransform's translate keyed, seeking between the keys moves the Template point
    positions and re-authors the TemplateWire guide;
  - unflagging the GeoTransform removes every Template guide prim and label;
  - flagging a 999 x 999 face grid authors its 1,998,000 edges while the main thread's worst gap
    stays within STALL_LIMIT_MS.

Shots: m363-template-display.png (the viewer framing the sphere and the flagged cube's wireframe, with
the flag ring in the node graph), m363-template-wire.png (a close-up of the wireframe).
"""
import json
import time
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
POPUP_DELAY_MS = 500
POLL_TIMEOUT_S = 30.0
WATCHDOG_S = 300
NODE_GAP = 300
KNOB_NAME = "templateDisplay"
ACTION_NAME = "templateDisplay"
SPHERE, CUBE, GRID = 3, 2, 1
CUBE_OFFSET_X = 2.5
DOLLY_OUT_STEPS = 6
DOLLY_IN_STEPS = 3
CUBE_EDGES = 12
CUBE_POINTS = 8
GRID_SEGMENTS = 999
GRID_EDGES = 2 * GRID_SEGMENTS * (GRID_SEGMENTS + 1)
HEAVY_TIMEOUT_S = 120.0
HEARTBEAT_MS = 10
HOVER_SWEEP_MS = 30
HOVER_SWEEP_STEPS = 40
STALL_LIMIT_MS = 100.0
STALL_LOG = os.environ.get("NATRON_STALL_LOG", "")
PICK_MARGIN = 12
ANIM_FIRST, ANIM_LAST = 1, 10
# Towards the sphere: the cube sits at the view's right edge, and labels off screen are not painted.
ANIM_SHIFT_X = -1.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Q_ARG, Q_RETURN_ARG, Qt, QTimer
    from PySide6.QtGui import QMouseEvent, QWheelEvent
    from PySide6.QtWidgets import QApplication, QMainWindow, QMenu

    import guitest as gt
    from guitest import check, report, require

    import faulthandler
    _watchdog_file = open(os.path.join(gt.OUT, "watchdog.txt"), "w")
    faulthandler.dump_traceback_later(WATCHDOG_S, exit=True, file=_watchdog_file)

    _held = []

    def graph_view():
        views = [v for v in gt.widgets_of("NodeGraph") if v.isVisible()]
        if not views:
            return None
        _held.append(views[0])
        return views[0]

    def create(plugin_id, x, y):
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}
        node = app.createNode(plugin_id, -1, None, props)
        require(node is not None, "create " + plugin_id, gt.plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def flag_of(node):
        return node.getParam(KNOB_NAME)

    def flagged(node):
        param = flag_of(node)
        return param is not None and bool(param.get())

    def ring_shown(view, node):
        return QMetaObject.invokeMethod(view, "isNodeTemplateRingShown", Qt.DirectConnection,
                                        Q_RETURN_ARG("bool"), Q_ARG(str, node.getScriptName()))

    def ring_count(view, nodes):
        return sum(1 for n in nodes if ring_shown(view, n))

    def edit_menu_action(prefix):
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and gt.class_name(w) == "Gui" and w.menuBar() is not None:
                for act in w.menuBar().actions():
                    menu = gt.menu_of(act)
                    if menu is not None and act.text().replace("&", "").lower().startswith("edit"):
                        for a in menu.actions():
                            if a.text().replace("&", "").lower().startswith(prefix):
                                return a
        return None

    def open_popups():
        return [w for w in QApplication.topLevelWidgets() if isinstance(w, QMenu) and w.isVisible()]

    def find_action(menu, name, seen):
        for a in menu.actions():
            if a.objectName() == name:
                return a
            sub = gt.menu_of(a)
            if sub is not None and id(sub) not in seen:
                seen.add(id(sub))
                found = find_action(sub, name, seen)
                if found is not None:
                    return found
        return None

    def right_click_and_pick(view, node, outcome):
        """Right-clicks node, which opens the blocking graph menu, and from a timer inside that menu's
        event loop records the Template Display action's state and triggers it when enabled."""
        def pick():
            try:
                popups = open_popups()
                action = None
                for popup in popups:
                    action = find_action(popup, ACTION_NAME, set())
                    if action is not None:
                        break
                outcome["found"] = action is not None
                if action is not None:
                    outcome["enabled"] = action.isEnabled()
                    if action.isEnabled():
                        action.trigger()
            except Exception:
                outcome["error"] = traceback.format_exc()
            finally:
                for popup in open_popups():
                    popup.close()

        x, y = node.getPosition()
        w, h = node.getSize()
        view.centerOn(QPointF(x + w / 2.0, y + h / 2.0))
        QApplication.processEvents()
        pos = view.mapFromScene(QPointF(x + w / 2.0, y + h / 2.0))
        QTimer.singleShot(POPUP_DELAY_MS, pick)
        press = QMouseEvent(QEvent.MouseButtonPress, QPointF(pos), view.viewport().mapToGlobal(QPointF(pos)), Qt.RightButton, Qt.RightButton, Qt.NoModifier)
        QApplication.sendEvent(view.viewport(), press)
        release = QMouseEvent(QEvent.MouseButtonRelease, QPointF(pos), view.viewport().mapToGlobal(QPointF(pos)), Qt.RightButton, Qt.NoButton, Qt.NoModifier)
        QApplication.sendEvent(view.viewport(), release)
        QApplication.processEvents()
        check("error" not in outcome, "the menu callback ran without error %s" % outcome.get("error", ""))

    def steps():
        ok = yield ("until", lambda: graph_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the node graph is up")
        gt.close_all_panels()
        yield ("sleep", SETTLE_MS)

        gt.section("template display")
        a = create("GeoPrimitive", 0, 0)
        b = create("GeoPrimitive", 0, NODE_GAP)
        blur = create("Blur", 0, 2 * NODE_GAP)
        nodes = [a, b]
        check(flag_of(a) is not None and flag_of(b) is not None, "the GeoPrimitive nodes have the Template Display knob")
        check(flag_of(blur) is None, "the Blur has no Template Display knob")

        flag_of(a).setValue(True)
        yield ("sleep", SETTLE_MS)
        view = graph_view()
        require(view is not None, "the node graph is still up")
        check(flagged(a) and not flagged(b), "A is flagged, B is not")
        check(ring_shown(view, a) and not ring_shown(view, b), "the ring is drawn on A only")

        app.clearSelection()
        app.selectNode(b, True)
        yield ("sleep", SETTLE_MS)
        outcome = {}
        right_click_and_pick(view, b, outcome)
        check(outcome.get("found", False), "the right-click menu has a Template Display action")
        check(outcome.get("enabled", False), "Template Display is enabled with only B selected")
        yield ("sleep", SETTLE_MS)
        check(flagged(b) and not flagged(a), "the menu action leaves only B flagged")
        check(ring_count(view, nodes) == 1 and ring_shown(view, b), "the hook reports one ring, on B")
        undo = edit_menu_action("undo")
        require(undo is not None, "an Edit menu undo action exists")
        undo.trigger()
        QApplication.processEvents()
        yield ("sleep", SETTLE_MS)
        check(flagged(a) and not flagged(b), "one undo flags A again and clears B")
        check(ring_count(view, nodes) == 1 and ring_shown(view, a), "after the undo the ring is on A")

        gt.section("the viewer serves the template")
        viewed = create("GeoPrimitive", 300, 0)
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "a Viewer exists")
        viewer.setPosition(300, NODE_GAP)
        require(viewer.connectInput(0, viewed), "connect the Viewer to the viewed GeoPrimitive")

        def scene_view():
            views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
            return views[0] if views else None

        def template_node():
            v = scene_view()
            value = v.property("natronGeoTemplateNode") if v is not None else None
            return "" if value is None else str(value)

        ok = yield ("until", lambda: gt.viewer_up() or scene_view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", lambda: template_node() == a.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "the flagged A is the template served with the viewed geometry (%r)" % (template_node(),))

        flag_of(b).setValue(True)
        ok = yield ("until", lambda: template_node() == b.getScriptName(), POLL_TIMEOUT_S)
        check(ok, "flagging B switches the template to B (%r)" % (template_node(),))
        check(flagged(b) and not flagged(a), "flagging B cleared A")

        flag_of(b).setValue(False)
        ok = yield ("until", lambda: template_node() == "", POLL_TIMEOUT_S)
        check(ok, "unflagging B leaves no template (%r)" % (template_node(),))

        gt.section("the template draws as a wireframe")

        def prop(name, default=None):
            v = scene_view()
            value = v.property(name) if v is not None else None
            return default if value is None else value

        def scene_drawn():
            return bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) and not prop("natronSceneError")

        def guide(name):
            """The [count, width, version] of a guide prim, or None while it is not authored."""
            entry = prop("natronGeoGuides", {}).get(name)
            return list(entry) if entry else None

        def template_guides():
            return sorted(str(name) for name in prop("natronGeoGuides", {}).keys() if str(name).startswith("Template"))

        def label_kinds():
            return dict(prop("natronGeoLabelKinds", {}))

        def labels(kind):
            return [list(entry) for entry in prop("natronGeoLabelList", []) if entry[0] == kind]

        def set_knob(name, value):
            param = viewer.getParam(name)
            require(param is not None, "the Viewer has a %s knob" % name)
            param.setValue(value)

        def selection():
            value = prop("natronSceneSelection")
            return sorted(str(p) for p in value) if value else []

        def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
            QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers))

        def pan(start, end, steps=8):
            """Drags with the default preset's Alt+left pan, so what was under start ends under end."""
            v = scene_view()
            mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, Qt.AltModifier)
            for i in range(1, steps + 1):
                mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton, Qt.AltModifier)
            mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, Qt.AltModifier)
            QApplication.processEvents()

        def click(pos):
            v = scene_view()
            mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
            mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
            QApplication.processEvents()

        def drag(start, end, steps=8):
            v = scene_view()
            mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
            for i in range(1, steps + 1):
                mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / steps), Qt.NoButton, Qt.LeftButton)
            mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
            QApplication.processEvents()

        def hover(pos):
            v = scene_view()
            mouse(v, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
            QApplication.processEvents()

        def settle():
            v = scene_view()
            if v is not None:
                v.update()
            return ("sleep", SETTLE_MS)

        def dolly(steps, direction=-1):
            v = scene_view()
            pos = QPointF(v.width() / 2.0, v.height() / 2.0)
            for _ in range(steps):
                QApplication.sendEvent(v, QWheelEvent(pos, QPointF(v.mapToGlobal(pos.toPoint())), QPoint(0, 0), QPoint(0, 120 * direction),
                                                      Qt.NoButton, Qt.NoModifier, Qt.NoScrollPhase, False))
            QApplication.processEvents()

        viewed.getParam("type").setValue(SPHERE)
        cube = create("GeoPrimitive", 600, 0)
        cube.getParam("type").setValue(CUBE)
        cube.getParam("cubeSubdivisions").set(1, 1, 1)
        moved = create("GeoTransform", 600, NODE_GAP)
        require(moved.connectInput(0, cube), "connect the GeoTransform to the cube")
        moved.getParam("translate").set(CUBE_OFFSET_X, 0.0, 0.0)
        require(flag_of(moved) is not None, "the GeoTransform has the Template Display knob")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the sphere (%r)" % (prop("natronSceneError"),))
        scene_view().setProperty("natronGeoPublishLabels", True)
        # The view was framed on the card viewed first, and framing leaves guides out, so the cube
        # beside the sphere starts outside it and none of its labels would be painted.
        dolly(DOLLY_OUT_STEPS)
        set_knob("pointNumbers", False)
        set_knob("useDisplayedSettingsTemplate", False)
        set_knob("pointNumbersTemplate", True)
        flag_of(moved).setValue(True)
        ok = yield ("until", lambda: template_node() == moved.getScriptName(), POLL_TIMEOUT_S)
        require(ok, "the flagged GeoTransform is the template (%r)" % (template_node(),))

        ok = yield ("until", lambda: guide("TemplateWire") is not None and guide("TemplateWire")[0] == CUBE_EDGES, POLL_TIMEOUT_S)
        check(ok, "the guides list the cube's wireframe with %d segments (%r)" % (CUBE_EDGES, guide("TemplateWire")))

        def numbered():
            kinds = label_kinds()
            return kinds.get("pointNumbersTemplate", 0) == CUBE_POINTS and "pointNumbers" not in kinds

        ok = yield ("until", lambda: (scene_view().update() or True) and numbered(), POLL_TIMEOUT_S)
        check(ok, "Template point numbers label the cube's %d points and no displayed point number is painted (%r)"
              % (CUBE_POINTS, label_kinds()))
        numbered_points = labels("pointNumbersTemplate")
        cube_centre = QPointF(sum(float(e[2]) for e in numbered_points) / max(1, len(numbered_points)),
                              sum(float(e[3]) for e in numbered_points) / max(1, len(numbered_points)))
        set_knob("pointNumbersTemplate", False)
        yield settle()
        gt.shot("m363-template-display.png")
        # The dolly closes in on the view's centre, so the cube is brought there first.
        view_centre = QPointF(scene_view().width() / 2.0, scene_view().height() / 2.0)
        pan(cube_centre, view_centre)
        dolly(DOLLY_IN_STEPS, 1)
        yield settle()
        gt.shot("m363-template-wire.png")
        dolly(DOLLY_IN_STEPS)
        pan(view_centre, cube_centre)
        yield settle()

        set_knob("pointPositionsTemplate", True)
        ok = yield ("until", lambda: (scene_view().update() or True) and len(labels("pointPositionsTemplate")) == CUBE_POINTS,
                    POLL_TIMEOUT_S)
        require(ok, "Template point positions label the cube's points (%r)" % (label_kinds(),))
        corners = {}
        for _, text, x, y in labels("pointPositionsTemplate"):
            corners[tuple(round(float(c), 3) for c in str(text).split(","))] = QPointF(float(x), float(y))
        set_knob("pointPositionsTemplate", False)
        require(len(corners) == CUBE_POINTS, "the cube's %d corners are told apart (%r)" % (CUBE_POINTS, corners))
        edges = [(a, b) for a in corners for b in corners if a < b and sum(1 for i in range(3) if a[i] != b[i]) == 1]
        check(len(edges) == CUBE_EDGES, "the corners make %d edges (%d)" % (CUBE_EDGES, len(edges)))
        for a, b in edges:
            middle = (corners[a] + corners[b]) * 0.5
            click(QPoint(int(round(middle.x())), int(round(middle.y()))))
            yield settle()
            check(selection() == [], "a click on the cube's edge %r-%r selects nothing (%r)" % (a, b, selection()))
        xs = [p.x() for p in corners.values()]
        ys = [p.y() for p in corners.values()]
        drag(QPointF(min(xs) - PICK_MARGIN, min(ys) - PICK_MARGIN), QPointF(max(xs) + PICK_MARGIN, max(ys) + PICK_MARGIN))
        yield settle()
        check(selection() == [], "a marquee around the cube selects nothing (%r)" % (selection(),))

        gt.section("an animated template redraws at every frame")
        py_viewer = app.getViewer(viewer.getScriptName())
        require(py_viewer is not None, "the Viewer has a Python viewer")
        translate = moved.getParam("translate")
        translate.setValueAtTime(CUBE_OFFSET_X, ANIM_FIRST, 0)
        translate.setValueAtTime(CUBE_OFFSET_X + ANIM_SHIFT_X, ANIM_LAST, 0)
        set_knob("pointPositionsTemplate", True)

        def template_xs():
            scene_view().update()
            return sorted(round(float(str(text).split(",")[0]), 3) for _, text, _, _ in labels("pointPositionsTemplate"))

        def shifted_by(base, dx):
            xs = template_xs()
            return len(xs) == CUBE_POINTS and all(abs(x - (b + dx)) < 1e-3 for x, b in zip(xs, base))

        py_viewer.seek(ANIM_FIRST)
        ok = yield ("until", lambda: len(template_xs()) == CUBE_POINTS, POLL_TIMEOUT_S)
        require(ok, "at frame %d the template's points are labelled (%r)" % (ANIM_FIRST, template_xs()))
        yield settle()
        base = template_xs()
        wire_before = guide("TemplateWire")
        py_viewer.seek(ANIM_LAST)
        ok = yield ("until", lambda: shifted_by(base, ANIM_SHIFT_X), POLL_TIMEOUT_S)
        check(ok, "at frame %d the template's points follow the animated translate by %.1f (%r from %r)"
              % (ANIM_LAST, ANIM_SHIFT_X, template_xs(), base))
        wire_after = guide("TemplateWire")
        check(wire_before is not None and wire_after is not None and wire_before[2] != wire_after[2],
              "stepping the timeline re-authors the template wireframe (%r, %r)" % (wire_before, wire_after))
        py_viewer.seek(ANIM_FIRST)
        ok = yield ("until", lambda: shifted_by(base, 0.0), POLL_TIMEOUT_S)
        check(ok, "stepping back to frame %d moves the template back (%r)" % (ANIM_FIRST, template_xs()))
        set_knob("pointPositionsTemplate", False)

        flag_of(moved).setValue(False)
        ok = yield ("until", lambda: (scene_view().update() or True) and not template_guides()
                    and not any(str(k).endswith("Template") for k in label_kinds()), POLL_TIMEOUT_S)
        check(ok, "unflagging the GeoTransform removes every Template prim and label (%r, %r)" % (template_guides(), label_kinds()))
        set_knob("pointNumbersTemplate", False)

        gt.section("a million-point template keeps the viewer interactive")

        def main_thread_waited_ms():
            """The calling thread's total time ready to run without a CPU."""
            with open("/proc/thread-self/schedstat") as f:
                return int(f.read().split()[1]) / 1000000.0

        # The main thread's gaps over a window, from a heartbeat timer, and StallMonitor's log if set.
        # A gap leaves out the time the thread waited for a CPU, which a host busy rendering adds.
        class Window(object):
            def __init__(self):
                self.timer = QTimer()
                self.timer.setInterval(HEARTBEAT_MS)
                self.timer.timeout.connect(self.tick)
                self.worst = 0.0
                self.worst_wall = 0.0
                self.begin = 0.0
                self.last = 0.0
                self.waited = 0.0
                self.view_wait_max = 0.0

            def tick(self):
                now = time.monotonic()
                waited = main_thread_waited_ms()
                wall = (now - self.last) * 1000.0 - HEARTBEAT_MS
                self.worst_wall = max(self.worst_wall, wall)
                self.worst = max(self.worst, wall - (waited - self.waited))
                self.last = now
                self.waited = waited

            def start(self):
                self.worst = 0.0
                self.worst_wall = 0.0
                self.begin = self.last = time.monotonic()
                self.waited = main_thread_waited_ms()
                self.view_wait_max = float(prop("natronSceneMainWaitMaxMs", 0.0) or 0.0)
                self.timer.start()

            def stop(self):
                self.tick()
                self.timer.stop()
                stalls = []
                if STALL_LOG and os.path.isfile(STALL_LOG):
                    with open(STALL_LOG) as f:
                        for raw in f:
                            try:
                                s = json.loads(raw)
                                if float(s["start_ms"]) >= self.begin * 1000.0 and float(s["duration_ms"]) > STALL_LIMIT_MS:
                                    stalls.append((float(s["start_ms"]) - self.begin * 1000.0, float(s["duration_ms"])))
                            except (KeyError, TypeError, ValueError):
                                continue
                return self.worst, stalls

        window = Window()

        def end_window(label):
            worst, stalls = window.stop()
            gt.report("NOTE %s: worst main-thread gap %.1f ms, %.1f ms with waiting for a CPU (budget %.0f ms)%s" %
                      (label, worst, window.worst_wall, STALL_LIMIT_MS, "" if STALL_LOG else "; NATRON_STALL_LOG not set, heartbeat only"))
            gt.report("NOTE %s: viewer main-thread blocking wait max %.1f ms (at window start %.1f ms; the property only ever rises, so a value above the start figure came from this window)" %
                      (label, float(prop("natronSceneMainWaitMaxMs", 0.0) or 0.0), window.view_wait_max))
            check(worst <= STALL_LIMIT_MS, "%s: the main thread's worst gap %.1f ms stays within %.0f ms" % (label, worst, STALL_LIMIT_MS))
            check(not stalls, "%s: StallMonitor logs no stall over %.0f ms (got %r)" % (label, STALL_LIMIT_MS, stalls[:5]))

        grid = create("GeoPrimitive", 900, 0)
        grid.getParam("type").setValue(GRID)
        grid.getParam("gridRows").setValue(GRID_SEGMENTS)
        grid.getParam("gridColumns").setValue(GRID_SEGMENTS)
        yield settle()
        # The view is looked up once: wrapping every widget each poll would itself stall the thread.
        heavy_view = scene_view()
        require(heavy_view is not None, "the 3D view is still up")
        _held.append(heavy_view)

        # Moves the pointer back and forth across the view with no button down while a window
        # runs, so the hover picks it asks for are measured with everything else.
        class HoverSweep(object):
            def __init__(self, view):
                self.view = view
                self.timer = QTimer()
                self.timer.setInterval(HOVER_SWEEP_MS)
                self.timer.timeout.connect(self.tick)
                self.step = 0
                self.moves = 0
                self.waits = 0
                self.posted = 0
                self.applied = 0

            def tick(self):
                w, h = self.view.width(), self.view.height()
                phase = self.step % (2 * HOVER_SWEEP_STEPS)
                along = phase if phase < HOVER_SWEEP_STEPS else 2 * HOVER_SWEEP_STEPS - phase
                pos = QPoint(int(w * (0.1 + 0.8 * along / float(HOVER_SWEEP_STEPS))), int(h * (0.3 + 0.4 * along / float(HOVER_SWEEP_STEPS))))
                mouse(self.view, QEvent.MouseMove, pos, Qt.NoButton, Qt.NoButton)
                self.step += 1
                self.moves += 1

            def start(self):
                self.step = 0
                self.moves = 0
                self.waits = int(self.view.property("natronSceneHoverPickWaits") or 0)
                self.posted = int(self.view.property("natronSceneHoverPicksPosted") or 0)
                self.applied = int(self.view.property("natronSceneHoverPicksApplied") or 0)
                self.timer.start()

            def stop(self, label):
                self.timer.stop()
                QApplication.sendEvent(self.view, QEvent(QEvent.Leave))
                waits = int(self.view.property("natronSceneHoverPickWaits") or 0)
                posted = int(self.view.property("natronSceneHoverPicksPosted") or 0) - self.posted
                applied = int(self.view.property("natronSceneHoverPicksApplied") or 0) - self.applied
                gt.report("NOTE %s: %d hover moves, %d hover picks posted, %d shown, %d waited on, longest pick so far %d ms" %
                          (label, self.moves, posted, applied, waits - self.waits, int(self.view.property("natronSceneHoverPickLongestMs") or 0)))
                check(self.moves > 0, "%s: the pointer swept the view" % label)
                if bool(self.view.property("natronSceneRenderThread")):
                    check(waits == self.waits, "%s: no hover pick waits on the render thread (%d waits)" % (label, waits - self.waits))
                    check(posted > 0, "%s: hover picks get a turn between frames (%d posted)" % (label, posted))

        sweep = HoverSweep(heavy_view)

        def wired():
            heavy_view.update()
            entry = heavy_view.property("natronGeoGuides")
            wire = entry.get("TemplateWire") if entry else None
            return wire is not None and int(wire[0]) == GRID_EDGES

        window.start()
        sweep.start()
        flag_of(grid).setValue(True)
        ok = yield ("until", wired, HEAVY_TIMEOUT_S)
        sweep.stop("flagging the million-point grid")
        end_window("flagging the million-point grid")
        check(ok, "the grid's template wireframe holds its %d edges (%r)" % (GRID_EDGES, guide("TemplateWire")))
        flag_of(grid).setValue(False)
        ok = yield ("until", lambda: not template_guides(), HEAVY_TIMEOUT_S)
        check(ok, "unflagging the grid removes its Template prims (%r)" % (template_guides(),))

        faulthandler.cancel_dump_traceback_later()

    gt.run(steps())
except Exception:
    try:
        gt.report("FAIL script error: " + traceback.format_exc())
        gt.finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
