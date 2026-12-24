"""A Shift+Ctrl+pen press in the Viewer's 3D view sets the clone source of USDTexturePaint and GeoTexturePaint.

Graphs: USDRead(texture-paint-quad.usda) into USDTexturePaint and into Viewer1, then GeoPrimitive (grid)
into GeoUVFlatten into GeoTexturePaint with Viewer1 on GeoUVFlatten. Each paint node in turn has the only
open settings panel, which makes it the node the view paints into. Viewer 3D Navigation preset 0
(Ctrl+left tumbles, Shift+Ctrl+left sets the clone source).

For each node: with the viewer toolbar's Clone Tool, a Shift+Ctrl+pen press, drag and release is sent to the
SceneViewport as QTabletEvents. The view accepts the press, the view's natronScenePaintCloneSource
property puts the source at the pressed point and the camera does not move. With the Solid Paint Brush
Tool the Ctrl+pen drag is not taken by the view and tumbles; back on the Clone Tool the source is
still the first one. Last, a Shift+Ctrl+left mouse click with the Clone Tool still moves the source.

Events sent with sendEvent() skip the mouse events Qt synthesizes from a tablet event nobody accepted,
so this script sends them itself for every pen event the view leaves unaccepted, as the window system
path would. Run through Tests/gui/run-gui-test.sh at 1920x1080. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/), one PNG per screenshot. Exit status 0 only if every
check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
CAMERA_POLL_MS = 100
CAMERA_STABLE_READS = 5
SETTLE_MS = 500
STARTUP_TIMEOUT_S = 60.0
CTRL_TUMBLE_PRESET = 0
GRID = 1
GRID_SIZE = 2.
GRID_DIVISIONS = 8
CLONE_TOOL = "CloneTool"
PAINT_TOOL = "PaintSolidTool"
# Pen presses, in view pixels from the view centre, and the drag after each.
SOURCE_AT = (-80, -40)
NAVIGATE_AT = (60, 30)
MOUSE_AT = (40, -60)
DRAG = (160, 60)
DRAG_STEPS = 10
# The property holds the source's centre as floating point widget coordinates.
TOLERANCE_PX = 1.0

try:
    import NatronEngine
    from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
    from PySide6.QtGui import QMouseEvent, QPointingDevice, QTabletEvent
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit

    CLONE_SOURCE_MODIFIERS = Qt.ShiftModifier | Qt.ControlModifier

    import guitest
    from guitest import (FIXTURES, check, close_all_panels, plugin_problem, report, require, run, section, shot,
                         viewer_up, widgets_of)

    scene_path = os.path.join(FIXTURES, "texture-paint-quad.usda")
    require(os.path.isfile(scene_path), "fixture exists: " + scene_path)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    end_run = guitest.finish

    def finish_restoring_navigation():
        navigation.setValue(original_navigation)
        end_run()

    # Every end of the run, a failed require() included, goes through finish(), which exits the
    # process at once, so no try/finally in steps() would run on it.
    guitest.finish = finish_restoring_navigation
    finish = finish_restoring_navigation
    navigation.setValue(CTRL_TUMBLE_PRESET)

    def make(plugin):
        node = app.createNode(plugin)
        require(node is not None, "create " + plugin, plugin_problem(plugin))
        return node

    usd = make("USDRead")
    usd.getParam("filename").setValue(scene_path)
    usd_paint = make("USDTexturePaint")
    grid = make("GeoPrimitive")
    grid.getParam("type").setValue(GRID)
    grid.getParam("gridSize").set(GRID_SIZE, GRID_SIZE)
    grid.getParam("gridRows").setValue(GRID_DIVISIONS)
    grid.getParam("gridColumns").setValue(GRID_DIVISIONS)
    flatten = make("GeoUVFlatten")
    geo_paint = make("GeoTexturePaint")
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    for i, node in enumerate((usd, usd_paint)):
        node.setPosition(0, 100 * i)
    for i, node in enumerate((grid, flatten, geo_paint)):
        node.setPosition(300, 100 * i)
    viewer.setPosition(150, 400)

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
        return view() is not None and bool(prop("natronSceneSynced")) and bool(prop("natronSceneShown")) \
            and not prop("natronSceneError")

    def clone_source():
        """The drawn clone source as (x, y) in widget coordinates, or None."""
        value = list(prop("natronScenePaintCloneSource", []) or [])
        return (float(value[0]), float(value[1])) if len(value) >= 2 else None

    def source_at(p):
        s = clone_source()
        return s is not None and abs(s[0] - p.x()) <= TOLERANCE_PX and abs(s[1] - p.y()) <= TOLERANCE_PX

    def free_camera():
        return list(prop("natronSceneFreeCamera", []) or [])

    def settled_camera():
        """The published free camera once it has read the same on CAMERA_STABLE_READS reads in a row, after a
        repaint is requested; the last read if it never settles within POLL_TIMEOUT_S."""
        deadline = time.time() + POLL_TIMEOUT_S
        last, same = None, 0
        while True:
            v = view()
            if v is not None:
                v.update()
            yield ("sleep", CAMERA_POLL_MS)
            now = free_camera()
            same = same + 1 if (now == last and len(now) == 7) else 0
            last = now
            if same >= CAMERA_STABLE_READS or time.time() > deadline:
                return last

    def camera_holds(camera):
        """Whether the published free camera still equals camera on each of CAMERA_STABLE_READS repaints."""
        held = True
        for _ in range(CAMERA_STABLE_READS):
            v = view()
            if v is not None:
                v.update()
            yield ("sleep", CAMERA_POLL_MS)
            held = held and free_camera() == camera
        return held

    def node_graph_view():
        views = [w for w in widgets_of("NodeGraph") if w.isVisible()]
        return hold(views[0]) if views else None

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            try:
                if not panel.isVisible():
                    continue
                for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                    if w.text() == label:
                        return panel
            except RuntimeError:
                continue
        return None

    def open_panel(node):
        graph = node_graph_view()
        require(graph is not None, "the node graph is on screen")
        app.clearSelection()
        app.selectNode(node, True)
        QMetaObject.invokeMethod(graph, "showSelectedNodeSettingsPanel")

    def set_a(node):
        """Points the viewer's input 0 at node: connectInput refuses an input that is already connected."""
        viewer.disconnectInput(0)
        return viewer.connectInput(0, node)

    def tool_action(tool_id):
        """The viewer toolbar's action for tool_id, from the visible tool buttons."""
        for button in widgets_of("ViewerToolButton"):
            try:
                if not button.isVisible():
                    continue
                for act in button.actions():
                    data = act.data()
                    if data and len(data) > 1 and data[1] == tool_id:
                        return hold(act)
            except RuntimeError:
                continue
        return None

    def pick_tool(tool_id):
        action = tool_action(tool_id)
        require(action is not None, "the viewer toolbar offers " + tool_id)
        action.trigger()
        QApplication.processEvents()

    MOUSE_KINDS = {
        QEvent.TabletPress: QEvent.MouseButtonPress,
        QEvent.TabletMove: QEvent.MouseMove,
        QEvent.TabletRelease: QEvent.MouseButtonRelease,
    }

    def pen(v, kind, pos, modifiers):
        """Sends a pen event to v and, if v leaves it unaccepted, the mouse event Qt would make of it.
        Whether v accepted the pen event."""
        button = Qt.NoButton if kind == QEvent.TabletMove else Qt.LeftButton
        buttons = Qt.NoButton if kind == QEvent.TabletRelease else Qt.LeftButton
        local = QPointF(pos)
        global_pos = QPointF(v.mapToGlobal(pos))
        device = QPointingDevice.primaryPointingDevice()
        event = QTabletEvent(kind, device, local, global_pos, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, modifiers, button, buttons)
        QApplication.sendEvent(v, event)
        accepted = event.isAccepted()
        if not accepted:
            QApplication.sendEvent(v, QMouseEvent(MOUSE_KINDS[kind], local, global_pos, button, buttons, modifiers))
        return accepted

    def pen_drag(v, start, delta, modifiers):
        """A pen press at start, a drag by delta and a release. Whether the view accepted the press."""
        pressed = pen(v, QEvent.TabletPress, start, modifiers)
        for i in range(1, DRAG_STEPS + 1):
            pen(v, QEvent.TabletMove, start + delta * (i / float(DRAG_STEPS)), modifiers)
        pen(v, QEvent.TabletRelease, start + delta, modifiers)
        QApplication.processEvents()
        return pressed

    def mouse_click(v, pos, modifiers):
        local = QPointF(pos)
        global_pos = QPointF(v.mapToGlobal(pos))
        QApplication.sendEvent(v, QMouseEvent(QEvent.MouseButtonPress, local, global_pos, Qt.LeftButton,
                                              Qt.LeftButton, modifiers))
        QApplication.sendEvent(v, QMouseEvent(QEvent.MouseButtonRelease, local, global_pos, Qt.LeftButton,
                                              Qt.NoButton, modifiers))
        QApplication.processEvents()

    def clone_checks(name, tag):
        v = view()
        require(v is not None, "the 3D view is on screen")
        v.activateWindow()
        v.setFocus()
        centre = v.rect().center()
        source = centre + QPoint(*SOURCE_AT)
        navigate = centre + QPoint(*NAVIGATE_AT)
        clicked = centre + QPoint(*MOUSE_AT)
        drag = QPoint(*DRAG)

        section(name + ": Shift+Ctrl+pen with the Clone Tool")
        pick_tool(CLONE_TOOL)
        yield ("sleep", SETTLE_MS)
        report("NOTE clone source before any press: %r" % (clone_source(),))
        check(clone_source() is None, "no clone source is drawn before any press")
        camera = free_camera()
        accepted = pen_drag(v, source, drag, CLONE_SOURCE_MODIFIERS)
        check(accepted, "the view accepts the Shift+Ctrl+pen press")
        ok = yield ("until", lambda: source_at(source), POLL_TIMEOUT_S)
        report("NOTE pressed at %r, clone source %r" % ((source.x(), source.y()), clone_source()))
        check(ok, "the clone source is drawn at the pressed point")
        after = free_camera()
        report("NOTE free camera before %r after %r" % (camera, after))
        check(len(camera) == 7 and after == camera, "the camera did not move")
        yield ("sleep", SETTLE_MS)
        shot("m767-%s-pen-clone-source.png" % tag)

        section(name + ": Ctrl+pen with the Solid Paint Brush Tool")
        pick_tool(PAINT_TOOL)
        camera = yield from settled_camera()
        accepted = pen_drag(v, navigate, drag, Qt.ControlModifier)
        check(not accepted, "the view leaves the Ctrl+pen press to navigation")
        yield ("until", lambda: len(free_camera()) == 7 and free_camera()[4:6] != camera[4:6], POLL_TIMEOUT_S)
        after = free_camera()
        report("NOTE free camera before %r after %r" % (camera, after))
        check(len(camera) == 7 and len(after) == 7 and camera[4:6] != after[4:6], "the Ctrl+pen drag tumbles")
        pick_tool(CLONE_TOOL)
        v.update()
        yield ("sleep", SETTLE_MS)
        yield ("until", lambda: source_at(source), POLL_TIMEOUT_S)
        report("NOTE clone source back on the Clone Tool %r" % (clone_source(),))
        check(source_at(source), "the clone source is still the pen's first press")

        section(name + ": Shift+Ctrl+left click with the Clone Tool")
        camera = yield from settled_camera()
        mouse_click(v, clicked, CLONE_SOURCE_MODIFIERS)
        ok = yield ("until", lambda: source_at(clicked), POLL_TIMEOUT_S)
        report("NOTE clicked at %r, clone source %r" % ((clicked.x(), clicked.y()), clone_source()))
        check(ok, "a Shift+Ctrl+left click still moves the clone source")
        held = yield from camera_holds(camera)
        check(held, "the click did not move the camera")

    def steps():
        require(usd_paint.connectInput(0, usd), "connect USDTexturePaint to the USDRead")
        require(flatten.connectInput(0, grid), "connect GeoUVFlatten to the grid")
        require(geo_paint.connectInput(0, flatten), "connect GeoTexturePaint's Geometry input to GeoUVFlatten")
        require(set_a(usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")

        open_panel(usd_paint)
        ok = yield ("until", lambda: panel_of(usd_paint) is not None, POLL_TIMEOUT_S)
        require(ok, "open USDTexturePaint's settings panel")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the quad (%r)" % (prop("natronSceneError"),))
        yield from clone_checks("USDTexturePaint", "usd")

        close_all_panels()
        require(set_a(flatten), "connect the Viewer to GeoUVFlatten")
        open_panel(geo_paint)
        ok = yield ("until", lambda: panel_of(geo_paint) is not None and panel_of(usd_paint) is None, POLL_TIMEOUT_S)
        require(ok, "only GeoTexturePaint's settings panel is open")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the 3D view shows the grid (%r)" % (prop("natronSceneError"),))
        yield ("sleep", SETTLE_MS)
        yield from clone_checks("GeoTexturePaint", "geo")

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
