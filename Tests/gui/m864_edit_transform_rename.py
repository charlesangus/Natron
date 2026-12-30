"""USDEditTransform handles after a rename: the node handle tool keeps drawing and dragging the
handles of a USDEditTransform renamed away and back, whose authored op follows its script name.

Graph: GeoPrimitive -> GeoToUSD (Path Prefix /geo) -> USDEditTransform Edit (pattern /geo/mesh_0)
-> Viewer1. With Edit's panel open and the node handle tool picked, it:
  - checks the handles draw under the node's first name;
  - renames Edit to RenamedEdit and straight back to Edit, with no drag between, so the rename
    back is served from the viewer's cached stage, checking the handles draw after each rename;
  - then drags the first handle (press, two moves, release): the translate knob changes and the
    handles move;
  - does the rename there and back and the drag once more.

Handles are read from natronSceneTransformHandles (handle, x, y). Run through
Tests/gui/run-gui-test.sh at 1920x1080. The screenshot (m864-*.png) and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
MESH = "/geo/mesh_0"
FIRST_NAME = "Edit"
OTHER_NAME = "RenamedEdit"
DRAG_STEP_PX = 15
MOVE_PX = 2.0
TOL = 1e-6

try:
    from PySide6.QtCore import QEvent, QMetaObject, QPointF, Qt
    from PySide6.QtGui import QMouseEvent
    from PySide6.QtWidgets import QApplication, QWidget

    import guitest as gt
    from guitest import check, finish, plugin_problem, require, run, section, shot, viewer_up, widgets_of

    primitive = app.createNode("GeoPrimitive")
    require(primitive is not None, "create GeoPrimitive", plugin_problem("GeoPrimitive"))
    to_usd = app.createNode("GeoToUSD")
    require(to_usd is not None, "create GeoToUSD", plugin_problem("GeoToUSD"))
    # The Path Prefix default follows the node name; pin it so MESH is stable.
    to_usd.getParam("pathPrefix").setValue("/geo")
    require(to_usd.connectInput(0, primitive), "connect the GeoToUSD to the GeoPrimitive")
    edit = app.createNode("USDEditTransform")
    require(edit is not None, "create USDEditTransform", plugin_problem("USDEditTransform"))
    edit.setScriptName(FIRST_NAME)
    require(edit.connectInput(0, to_usd), "connect the USDEditTransform to the GeoToUSD")
    edit.getParam("primPattern").setValue(MESH)
    translate = edit.getParam("translate")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    primitive.setPosition(0, 0)
    to_usd.setPosition(0, 100)
    edit.setPosition(0, 200)
    viewer.setPosition(0, 320)
    _held = []

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return views[0] if views else None

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def control(bar_name, name):
        tabs = widgets_of("ViewerTab")
        if not tabs:
            return None
        _held.append(tabs[0])
        b = tabs[0].findChild(QWidget, bar_name)
        if b is None:
            return None
        # A child's wrapper lives only as long as its parent's.
        _held.append(b)
        found = [w for w in b.findChildren(QWidget) if w.objectName() == name]
        if found:
            _held.append(found[0])
        return found[0] if found else None

    def handle_points():
        """Where the view draws its transform handles, in widget coordinates."""
        value = prop("natronSceneTransformHandles")
        return [QPointF(float(h[1]), float(h[2])) for h in value] if value else []

    def mouse(kind, pos, button, buttons):
        v = view()
        event = QMouseEvent(kind, QPointF(pos), v.mapToGlobal(QPointF(pos)), button, buttons, Qt.NoModifier)
        QApplication.sendEvent(v, event)
        QApplication.processEvents()

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def translate_value():
        return [translate.getValue(i) for i in range(3)]

    def moved_from(before):
        now = handle_points()
        return bool(now) and (abs(now[0].x() - before.x()) > MOVE_PX or abs(now[0].y() - before.y()) > MOVE_PX)

    def open_edit_panel():
        gt.close_all_panels()
        app.clearSelection()
        app.selectNode(edit, True)
        graphs = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        require(graphs, "the node graph is on screen")
        QMetaObject.invokeMethod(graphs[0], "showSelectedNodeSettingsPanel")

    def op_label():
        return "xformOp:transform:" + edit.getScriptName()

    def wait_handles(what):
        yield settle()
        ok = yield ("until", lambda: scene_drawn() and len(handle_points()) > 0, POLL_TIMEOUT_S)
        check(ok, "the node handle tool draws the handles of %s on %s %s (error %r)"
              % (op_label(), MESH, what, gt.node_error(edit)))
        return ok

    def drag_first_handle(what):
        points = handle_points()
        if not points:
            check(False, "a handle of %s to drag %s" % (op_label(), what))
            return
        start = points[0]
        before = translate_value()
        mouse(QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton)
        mouse(QEvent.MouseMove, start + QPointF(DRAG_STEP_PX, 0), Qt.NoButton, Qt.LeftButton)
        mouse(QEvent.MouseMove, start + QPointF(2 * DRAG_STEP_PX, DRAG_STEP_PX), Qt.NoButton, Qt.LeftButton)
        mouse(QEvent.MouseButtonRelease, start + QPointF(2 * DRAG_STEP_PX, DRAG_STEP_PX), Qt.LeftButton, Qt.NoButton)
        ok = yield ("until", lambda: any(abs(a - b) > TOL for a, b in zip(translate_value(), before)), POLL_TIMEOUT_S)
        check(ok, "dragging a handle of %s %s changes the translate knob (%r, was %r)"
              % (op_label(), what, translate_value(), before))
        ok = yield ("until", lambda: moved_from(start), POLL_TIMEOUT_S)
        check(ok, "dragging a handle of %s %s moves the handles (%r, from %r)"
              % (op_label(), what, [(p.x(), p.y()) for p in handle_points()[:1]], (start.x(), start.y())))

    def steps():
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, edit), "connect the Viewer to the USDEditTransform")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the scene (%r)" % (prop("natronSceneError"),))
        require(gt.node_error(edit) == "", "the USDEditTransform matches %s (%r)" % (MESH, gt.node_error(edit)))

        section("first name")
        open_edit_panel()
        node_handle = control("sceneToolBar", "sceneToolNodeHandle")
        require(node_handle is not None, "the tool bar has the node handle tool")
        ok = yield ("until", lambda: node_handle.isEnabled(), POLL_TIMEOUT_S)
        require(ok, "the open USDEditTransform panel enables the node handle tool")
        node_handle.click()
        yield settle()
        require(prop("natronSceneTransformTool") == "nodeHandle",
                "clicking the node handle tool picks it (%r)" % (prop("natronSceneTransformTool"),))
        ok = yield from wait_handles("under its first name")
        require(ok, "the handles draw before any rename")

        # No drag between a rename and the rename back: the knobs are unchanged, so the rename
        # back reuses the stage cached under the first name instead of cooking again.
        for again in ("", " again"):
            for name, what in ((OTHER_NAME, "after renaming away" + again), (FIRST_NAME, "after renaming back" + again)):
                section("renamed " + name + again)
                edit.setScriptName(name)
                check(edit.getScriptName() == name, "the USDEditTransform is named %s (%r)" % (name, edit.getScriptName()))
                ok = yield from wait_handles(what)
            if ok:
                yield from drag_first_handle("after renaming back" + again)
                yield from wait_handles("after the drag after renaming back" + again)
        shot("m864-handles-after-rename.png")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
