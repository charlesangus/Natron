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

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QWidget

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

    def holds():
        v = view()
        if v is None:
            return "no scene view"
        return "holds %r, stale work %r, synced %r, shown %r, error %r, presents %r" % (
            list(v.property("natronSceneFrameHolds") or []), v.property("natronSceneStaleWork"),
            v.property("natronSceneSynced"), v.property("natronSceneShown"), v.property("natronSceneError"),
            v.property("natronScenePresentCount"))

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
        for t in widgets_of("ViewerTab"):
            if t.isVisible():
                return hold(t)
        return None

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

    def view_node(node, in3d):
        """Points the viewer's input 0 at node with the 2D/3D switch as asked, and waits for the scene
        view to show it."""
        v = viewer()
        current = v.getInput(0)
        if current is None or current.getScriptName() != node.getScriptName():
            v.disconnectInput(0)
            connected = v.connectInput(0, node)
            if not connected:
                yield settle()
                connected = v.connectInput(0, node)
            require(connected, "connect the Viewer to %s (input 0 was %r)" % (
                node.getScriptName(), current.getScriptName() if current is not None else None))
        param(v, "view3D").setValue(in3d)
        if not in3d:
            yield settle()
            return True
        started = time.time()
        yield ("sleep", 50)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        report("NOTE viewing %s took %.2f s" % (node.getScriptName(), time.time() - started))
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

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        import guitest
        guitest.finish()
    except (NameError, ImportError):
        traceback.print_exc()
        os._exit(1)
