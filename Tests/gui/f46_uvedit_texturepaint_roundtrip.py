"""Moving the viewer between GeoUVEdit and the GeoTexturePaint below it keeps the view live.

Graph: GeoPrimitive card (4 x 4 faces) into GeoUVProject (orthographic, so the card has a vertex uv
attribute) into GeoUVEdit into GeoTexturePaint (Tile Resolution 1K), with the Viewer on
GeoTexturePaint in 3D and GeoTexturePaint's settings panel open. A stroke is painted across the card
and baked with B. The viewer is then moved between GeoUVEdit and GeoTexturePaint several times, its
2D/3D switch toggled on the way, each time waiting for the view to show the scene. Then, viewing
GeoUVEdit with its panel open:
  - the UV view reads the layout: natronSceneUVPending false, triangles drawn, attribute "uv";
  - back in the free camera view, an edit upstream (the card's columns) is synced and presented: the
    view's natronScenePresentCount grows and the scene settles.
The Viewer is then deleted and a new one made, viewing GeoUVEdit, and both checks run again.

F46_SCENARIO=udim runs a longer session instead: GeoUVProject's U and V ranges halved so the card
spans UDIM tiles 1001, 1002, 1011 and 1012, then F46_PHASES phases of F46_STROKES_PER_PHASE strokes
spread over those tiles, each stroke on GeoTexturePaint or GeoUVEdit in turn, the 2D/3D switch
clicked on the viewer toolbar's 3D button (F46_SWITCH=knob sets view3D instead), a bake every
F46_BAKE_EVERY strokes and GeoTexturePaint's panel closed after phase F46_CLOSE_PANEL_AFTER (-1 keeps
it open). After each phase GeoUVEdit's UV view must read its layout and the free camera view must
present an upstream edit; the Viewer is then deleted and remade and checked again. F46_CONNECT=key
wires the Viewer with the node graph's 1 key, F46_MAX_VIEW_S fails any view slower than that, and
F46_STACKS_AFTER_S dumps Natron's native stacks into $NATRON_GUI_TEST_OUT when a view is slower.

Whenever a wait fails, the view's natronSceneFrameHolds and natronSceneStaleWork are reported, naming
the gate that kept frames from starting. Run through Tests/gui/run-gui-test.sh at 1920x1080.
Screenshots (f46-roundtrip-*.png) and results.txt go to $NATRON_GUI_TEST_OUT (default
build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))
# The view counts its presents only while this is set.
os.environ["NATRON_SCENE_RECORD_PRESENTS"] = "1"

POLL_TIMEOUT_S = 30.0
BAKE_TIMEOUT_S = 120.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 500
QUIET_MS = 1500
SEGMENTS = 4
ORTHOGRAPHIC = 0
TILE_1K = 0
ROUND_TRIPS = int(os.environ.get("F46_ROUND_TRIPS", "3"))
VIEW_CONTROL = "sceneViewControl"
DRAG_STEPS = 30
SCENARIO = os.environ.get("F46_SCENARIO", "basic")
PHASES = int(os.environ.get("F46_PHASES", "4"))
STROKES_PER_PHASE = int(os.environ.get("F46_STROKES_PER_PHASE", "10"))
# The phase after which GeoTexturePaint's panel is closed; -1 leaves it open throughout.
CLOSE_PANEL_AFTER = int(os.environ.get("F46_CLOSE_PANEL_AFTER", "1"))
# "connect" wires the Viewer from Python, "key" selects the node and presses 1 in the node graph.
CONNECT = os.environ.get("F46_CONNECT", "connect")
# "button" clicks the viewer toolbar's 3D button, "knob" sets view3D.
SWITCH = os.environ.get("F46_SWITCH", "button")
BAKE_EVERY = int(os.environ.get("F46_BAKE_EVERY", "5"))
# A view that takes longer than this to show gets the native stacks of Natron's threads dumped.
STACKS_AFTER_S = float(os.environ.get("F46_STACKS_AFTER_S", "0"))
STACKS_MAX = int(os.environ.get("F46_STACKS_MAX", "3"))
# Above 0, a view slower than this many seconds to show fails, so a slowdown is caught before it stalls.
MAX_VIEW_S = float(os.environ.get("F46_MAX_VIEW_S", "0"))

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtGui import QKeyEvent
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit, QWidget

    import guitest as gt
    from guitest import check, plugin_problem, report, require, run, section, shot, widgets_of

    def make(plugin, x, y):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getPluginID(), name))
        return p

    card = make("GeoPrimitive", 0, 0)
    param(card, "type").setValue(0)
    param(card, "cardRows").setValue(SEGMENTS)
    param(card, "cardColumns").setValue(SEGMENTS)
    project = make("GeoUVProject", 0, 120)
    require(project.connectInput(0, card), "connect GeoUVProject")
    param(project, "projection").setValue(ORTHOGRAPHIC)
    if SCENARIO == "udim":
        # Halving both ranges doubles the uvs, so the card spans tiles 1001, 1002, 1011 and 1012.
        param(project, "uRange").set(0.0, 0.5)
        param(project, "vRange").set(0.0, 0.5)
    edit = make("GeoUVEdit", 0, 240)
    require(edit.connectInput(0, project), "connect GeoUVEdit")
    paint = make("GeoTexturePaint", 0, 360)
    require(paint.connectInput(0, edit), "connect GeoTexturePaint")
    param(paint, "tileResolution").setValue(TILE_1K)
    # 0 Buffer, 1 Direct: Direct readies its paint when the brush hovers the view.
    param(paint, "paintModel").setValue(int(os.environ.get("F46_PAINT_MODEL", "0")))

    state = {}
    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def viewer():
        return state["viewer"]

    def cached(name, find):
        """find() once, then the same widget while it is alive and visible: scanning every widget on
        each 50 ms poll starves the event loop once the paint panel holds a row per stroke."""
        w = state.get(name)
        if w is not None:
            try:
                if w.isVisible():
                    return w
            except RuntimeError:
                pass
            state[name] = None
        w = find()
        state[name] = w
        return w

    def view():
        def find():
            views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
            return hold(views[0]) if views else None
        return cached("view_widget", find)

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def holds():
        v = view()
        if v is None:
            return "no scene view"
        text = "holds %r, stale work %r, synced %r, shown %r, error %r, presents %r" % (
            list(v.property("natronSceneFrameHolds") or []), v.property("natronSceneStaleWork"),
            v.property("natronSceneSynced"), v.property("natronSceneShown"), v.property("natronSceneError"),
            v.property("natronScenePresentCount"))
        if SCENARIO == "udim":
            extra = []
            for name in ("natronSceneEngineHeld", "natronSceneEngineDeferred", "natronSceneOutOfDate",
                         "natronSceneLoadsPending", "natronSceneLoadsHeld", "natronSceneSyncRequests",
                         "natronSceneSyncCount", "natronScenePaintsHeld", "natronSceneComposing",
                         "natronSceneRendererError", "natronSceneViewMode", "natronSceneUVLabelList",
                         "natronLiveSyncLost", "natronLiveSyncIncomplete", "natronPersistentMessages",
                         "natronLiveTextureVersions", "natronLiveTextureMaxVersionsPerKey", "natronLiveTextureRenders",
                         "natronLivePinnedNodes", "natronSceneEnginesRetired", "natronSceneRenderCount"):
                value = v.property(name)
                if value is not None:
                    extra.append("%s %r" % (name[len("natron"):], value))
            t = tab()
            button = t.findChild(QAbstractButton, "viewer3DButton") if t is not None else None
            if button is not None:
                extra.append("3D button checked %r enabled %r" % (button.isChecked(), button.isEnabled()))
            vn = state.get("viewer")
            if vn is not None:
                current = vn.getInput(0)
                extra.append("viewer input %r view3D %r" % (current.getScriptName() if current is not None else None,
                                                          vn.getParam("view3D").getValue()))
            text += "; " + ", ".join(extra)
        return text

    def present_count():
        return int(prop("natronScenePresentCount", 0) or 0)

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

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons,
                                              Qt.NoModifier))

    def drag(v, start, end):
        v.activateWindow()
        v.setFocus()
        mouse(v, QEvent.MouseMove, start, Qt.NoButton, Qt.NoButton)
        QApplication.processEvents()
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        for i in range(1, DRAG_STEPS + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (i / float(DRAG_STEPS)), Qt.NoButton, Qt.LeftButton)
            QApplication.processEvents()
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def tab():
        def find():
            for t in widgets_of("ViewerTab"):
                if t.isVisible():
                    return hold(t)
            return None
        return cached("tab_widget", find)

    def control():
        t = tab()
        if t is None:
            return None
        top = t.findChild(QWidget, "sceneTopBar")
        if top is None:
            return None
        found = [w for w in top.findChildren(QWidget) if w.objectName() == VIEW_CONTROL]
        return hold(found[0]) if found else None

    def pick_view(text):
        c = control()
        menu = gt.menu_of(c) if c is not None else None
        require(menu is not None, "the view control has a menu")
        hold(menu)
        menu.aboutToShow.emit()
        for action in menu.actions():
            if action.text().replace("&", "") == text:
                hold(action)
                action.trigger()
                QApplication.processEvents()
                return
        require(False, "the view control's menu has %s" % text)

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel_open(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return True
            except RuntimeError:
                continue
        return False

    def open_panel(node):
        """Brings node's settings panel to the front, opening it if need be."""
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")
        ok = yield ("until", lambda: panel_open(node), POLL_TIMEOUT_S)
        return ok

    def dump_stacks(name):
        import subprocess
        out = os.path.join(gt.OUT, name + ".txt")
        script = os.path.join(gt.ROOT, "Tests", "gui", "native-stacks.sh")
        subprocess.Popen(["bash", script, str(os.getpid()), out, "40"])
        report("NOTE dumping native stacks to %s: %s" % (out, holds()))

    def main_window():
        for w in QApplication.topLevelWidgets():
            if w.isVisible() and gt.class_name(w) == "Gui":
                return hold(w)
        return None

    def connect_by_key(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.setSelection([node])
        win = main_window()
        if win is not None:
            win.activateWindow()
        graph.setFocus()
        QApplication.processEvents()
        QApplication.sendEvent(graph, QKeyEvent(QEvent.KeyPress, Qt.Key_1, Qt.NoModifier))
        QApplication.sendEvent(graph, QKeyEvent(QEvent.KeyRelease, Qt.Key_1, Qt.NoModifier))
        QApplication.processEvents()

    def set_3d(in3d):
        v = viewer()
        if SWITCH != "button":
            param(v, "view3D").setValue(in3d)
            return
        t = tab()
        button = t.findChild(QAbstractButton, "viewer3DButton") if t is not None else None
        require(button is not None, "the viewer toolbar has its 3D button")
        hold(button)
        if bool(button.isChecked()) != bool(in3d):
            if not button.isEnabled():
                report("NOTE the 3D button is disabled when asked for %s: %s" % ("3D" if in3d else "2D", holds()))
            button.click()
            QApplication.processEvents()
        if bool(v.getParam("view3D").getValue()) != bool(in3d):
            report("NOTE the 3D button left view3D %r when asked for %r" % (v.getParam("view3D").getValue(), in3d))

    def view_node(node, in3d):
        """Points the viewer's input 0 at node with the 2D/3D switch as asked, and waits for the scene
        view to show it."""
        v = viewer()
        current = v.getInput(0)
        if CONNECT == "key" and (current is None or current.getScriptName() != node.getScriptName()):
            connect_by_key(node)
            yield ("sleep", 50)
            current = v.getInput(0)
        if current is None or current.getScriptName() != node.getScriptName():
            v.disconnectInput(0)
            connected = v.connectInput(0, node)
            if not connected:
                yield settle()
                connected = v.connectInput(0, node)
            require(connected, "connect the Viewer to %s (input 0 was %r)" % (
                node.getScriptName(), current.getScriptName() if current is not None else None))
        if SCENARIO == "udim":
            set_3d(in3d)
        else:
            param(v, "view3D").setValue(in3d)
        if not in3d:
            yield settle()
            return True
        started = time.time()
        yield ("sleep", 50)
        if STACKS_AFTER_S > 0 and state.get("stacks", 0) < STACKS_MAX:
            ok = yield ("until", scene_drawn, STACKS_AFTER_S)
            if not ok:
                state["stacks"] = state.get("stacks", 0) + 1
                dump_stacks("slow-view-%d" % state["stacks"])
                ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        else:
            ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        elapsed = time.time() - started
        report("NOTE viewing %s took %.2f s" % (node.getScriptName(), elapsed))
        if ok and MAX_VIEW_S > 0:
            check(elapsed <= MAX_VIEW_S, "viewing %s shows within %.0f s (%.2f s; %s)" % (
                node.getScriptName(), MAX_VIEW_S, elapsed, holds()))
        if not ok:
            report("NOTE viewing %s in 3D did not settle: %s" % (node.getScriptName(), holds()))
        return ok

    def bake_generation():
        return int(paint.getParam("bakeGeneration").getValue())

    def paint_idle():
        knob = paint.getParam("paintIdle")
        return knob is not None and bool(knob.getValue())

    def uv_ready():
        return (prop("natronSceneUVMode") is True and prop("natronSceneViewMode") == "uv"
                and prop("natronSceneUVPending") is False)

    def uv_state():
        return "pending %r, attribute %r, attributes %r, meshes %r, triangles %r; %s" % (
            prop("natronSceneUVPending"), prop("natronSceneUVAttribute"), prop("natronSceneUVAttributes"),
            prop("natronSceneUVMeshes"), prop("natronSceneUVTriangles"), holds())

    def check_live(when, tag, front):
        """With front's settings panel in front, the UV view of GeoUVEdit reads its layout and the 3D
        view presents an upstream edit."""
        section("UV view " + when)
        if front is not None:
            ok = yield from open_panel(front)
            check(ok, "%s, %s's settings panel is open" % (when, front.getScriptName()))
        pick_view("UV View")
        yield ("sleep", QUIET_MS)
        ok = yield ("until", lambda: uv_ready() and int(prop("natronSceneUVTriangles", 0) or 0) > 0, POLL_TIMEOUT_S)
        report("NOTE %s: %s" % (when, uv_state()))
        check(ok, "%s, the UV view reads GeoUVEdit's layout (%s)" % (when, uv_state()))
        check(str(prop("natronSceneUVAttribute", "")) == "uv",
              "%s, the UV view shows the uv attribute (%r)" % (when, prop("natronSceneUVAttribute")))
        shot("f46-roundtrip-uv-%s.png" % tag)

        section("3D view " + when)
        pick_view("Free Camera")
        ok = yield ("until", lambda: prop("natronSceneViewMode") != "uv" and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "%s, the free camera view shows the scene (%s)" % (when, holds()))
        yield ("sleep", QUIET_MS)
        before = present_count()
        columns = card.getParam("cardColumns")
        columns.setValue(columns.getValue() + 1)
        ok = yield ("until", lambda: present_count() > before and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "%s, the view presents the upstream edit (%d -> %d; %s)" % (when, before, present_count(), holds()))
        shot("f46-roundtrip-3d-%s.png" % tag)

    def steps():
        v = app.getNode("Viewer1")
        if v is None:
            v = app.createNode("Viewer")
        require(v is not None, "a Viewer exists")
        v.setPosition(0, 500)
        state["viewer"] = v

        section("Paint")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield from view_node(paint, True)
        require(ok, "the Viewer shows GeoTexturePaint in 3D (%s)" % holds())
        ok = yield from open_panel(paint)
        require(ok, "GeoTexturePaint's settings panel is open")
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()
        yield settle()
        generation = bake_generation()
        sv = view()
        w, h = sv.width(), sv.height()
        drag(sv, QPoint(int(w * 0.4), int(h * 0.5)), QPoint(int(w * 0.6), int(h * 0.5)))
        yield settle()
        key(Qt.Key_B)
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        check(ok, "the stroke bakes (bakeGeneration %d, was %d; idle %r)" % (bake_generation(), generation, paint_idle()))
        shot("f46-roundtrip-painted.png")

        section("Round trips")
        for trip in range(ROUND_TRIPS):
            ok = yield from view_node(edit, True)
            check(ok, "trip %d: the view shows GeoUVEdit (%s)" % (trip + 1, holds()))
            ok = yield from view_node(paint, False)
            yield ("sleep", SETTLE_MS)
            ok = yield from view_node(paint, True)
            check(ok, "trip %d: the view shows GeoTexturePaint in 3D after 2D (%s)" % (trip + 1, holds()))
            ok = yield from view_node(edit, False)
            ok = yield from view_node(edit, True)
            check(ok, "trip %d: the view shows GeoUVEdit after a 2D/3D toggle (%s)" % (trip + 1, holds()))
            ok = yield from view_node(paint, True)
            check(ok, "trip %d: the view shows GeoTexturePaint again (%s)" % (trip + 1, holds()))
            ok = yield from view_node(edit, True)
            generation = bake_generation()
            sv = view()
            w, h = sv.width(), sv.height()
            drag(sv, QPoint(int(w * 0.45), int(h * (0.3 + 0.1 * trip))), QPoint(int(w * 0.55), int(h * (0.3 + 0.1 * trip))))
            ok = yield from view_node(paint, True)
            check(ok, "trip %d: the view shows GeoTexturePaint right after a stroke on GeoUVEdit (%s)" % (trip + 1, holds()))
            ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
            report("NOTE trip %d: the stroke on GeoUVEdit baked: %r (generation %d, was %d)" % (trip + 1, ok, bake_generation(), generation))
        ok = yield from view_node(edit, True)
        check(ok, "the view settles on GeoUVEdit (%s)" % holds())
        yield from check_live("after the round trips, painting", "trips-paint", paint)
        yield from check_live("after the round trips", "trips", edit)

        section("New viewer")
        state["viewer"] = None
        state["view_widget"] = None
        state["tab_widget"] = None
        del _held[:]
        old = app.getNode("Viewer1")
        if old is not None:
            old.destroy()
        yield ("sleep", QUIET_MS)
        v = app.createNode("Viewer")
        require(v is not None, "a new Viewer is made")
        v.setPosition(200, 500)
        state["viewer"] = v
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the new viewer is up")
        ok = yield from view_node(edit, True)
        check(ok, "the new viewer shows GeoUVEdit (%s)" % holds())
        yield from check_live("in the new viewer, painting", "new-viewer-paint", paint)
        yield from check_live("in the new viewer", "new-viewer", edit)

    def close_panel(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                if any(w.text() == label for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel)):
                    hold(panel)
                    QMetaObject.invokeMethod(panel, "closePanel")
            except RuntimeError:
                continue
        QApplication.processEvents()

    def stroke_points(index, w, h):
        """The index-th stroke's ends: a short horizontal stroke on a 4 x 4 grid over the framed card,
        so consecutive strokes land in different uv tiles."""
        cell = index % 16
        cx = 0.32 + 0.12 * (cell % 4) + 0.01 * ((index // 16) % 3)
        cy = 0.32 + 0.12 * (cell // 4)
        return QPoint(int(w * (cx - 0.04)), int(h * cy)), QPoint(int(w * (cx + 0.04)), int(h * cy))

    def frame_top():
        key(Qt.Key_C)
        yield ("until", lambda: prop("natronSceneViewMode") == "top", POLL_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()

    def paint_stroke(index):
        sv = view()
        require(sv is not None, "a scene view to paint in")
        start, end = stroke_points(index, sv.width(), sv.height())
        drag(sv, start, end)
        yield settle()

    def bake():
        generation = bake_generation()
        key(Qt.Key_B)
        ok = yield ("until", lambda: bake_generation() > generation and paint_idle(), BAKE_TIMEOUT_S)
        report("NOTE bake: %r (generation %d, was %d, idle %r)" % (ok, bake_generation(), generation, paint_idle()))
        return ok

    def phase_check(when, tag, panel_open_now):
        ok = yield from view_node(edit, True)
        check(ok, "%s, the view shows GeoUVEdit (%s)" % (when, holds()))
        yield from check_live(when, tag, None)
        if panel_open_now:
            ok = yield from open_panel(paint)
            check(ok, "%s, GeoTexturePaint's panel is back in front" % when)

    def udim_steps():
        v = app.getNode("Viewer1")
        if v is None:
            v = app.createNode("Viewer")
        require(v is not None, "a Viewer exists")
        v.setPosition(0, 500)
        state["viewer"] = v

        section("Setup")
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield from view_node(paint, True)
        require(ok, "the Viewer shows GeoTexturePaint in 3D (%s)" % holds())
        ok = yield from open_panel(paint)
        require(ok, "GeoTexturePaint's settings panel is open")
        yield from phase_check("before painting", "udim-start", True)

        panel_is_open = True
        stroke = 0
        for phase in range(PHASES):
            section("Phase %d" % (phase + 1))
            for i in range(STROKES_PER_PHASE):
                on_edit = (i % 2) == 1
                target = edit if on_edit else paint
                if i % 3 == 2:
                    ok = yield from view_node(target, False)
                    yield ("sleep", 200)
                ok = yield from view_node(target, True)
                check(ok, "phase %d stroke %d: the view shows %s in 3D (%s)" % (
                    phase + 1, stroke + 1, target.getScriptName(), holds()))
                if i == 0 or i % 4 == 0:
                    yield from frame_top()
                yield from paint_stroke(stroke)
                stroke += 1
                if panel_is_open and BAKE_EVERY > 0 and stroke % BAKE_EVERY == 0:
                    ok = yield from view_node(paint, True)
                    yield from bake()
            shot("f46-udim-phase%d.png" % (phase + 1))
            yield from phase_check("after phase %d (%d strokes, panel %s)" % (
                phase + 1, stroke, "open" if panel_is_open else "closed"), "udim-phase%d" % (phase + 1), panel_is_open)
            if phase == CLOSE_PANEL_AFTER and panel_is_open:
                close_panel(paint)
                yield settle()
                panel_is_open = panel_open(paint)
                check(not panel_is_open, "after phase %d, GeoTexturePaint's panel is closed" % (phase + 1))
                yield from phase_check("right after closing GeoTexturePaint's panel", "udim-closed", False)

        section("New viewer")
        state["viewer"] = None
        state["view_widget"] = None
        state["tab_widget"] = None
        del _held[:]
        old = app.getNode("Viewer1")
        if old is not None:
            old.destroy()
        yield ("sleep", QUIET_MS)
        v = app.createNode("Viewer")
        require(v is not None, "a new Viewer is made")
        v.setPosition(200, 500)
        state["viewer"] = v
        ok = yield ("until", lambda: gt.viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the new viewer is up")
        yield from phase_check("in the new viewer", "udim-new-viewer", panel_is_open)
        ok = yield from view_node(paint, True)
        check(ok, "the new viewer shows GeoTexturePaint (%s)" % holds())
        yield from phase_check("in the new viewer, after viewing GeoTexturePaint", "udim-new-viewer-2", panel_is_open)

    run(udim_steps() if SCENARIO == "udim" else steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        import guitest
        guitest.finish()
    except (NameError, ImportError):
        traceback.print_exc()
        os._exit(1)
