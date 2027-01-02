"""Shared steps for the ui-tour-* docs screenshot scenes: finding a colour knob's row in a node
panel, an Edit Mode stroke, sending keys and mouse presses the way the window system delivers
them, waiting on the Viewer's 3D view, docking a panel beside it and dragging in the node graph.

Events go through QApplication.sendEvent, as the GUI tests send them: synthesized window-system
events do not reach Natron's widgets under Xvfb.
"""
import time

from PySide6.QtCore import QEvent, QMetaObject, QPoint, QPointF, Qt
from PySide6.QtGui import QCursor, QKeyEvent, QMouseEvent
from PySide6.QtWidgets import QApplication, QWidget

import _docshot as ds
import guitest as gt

STEP_MS = 300
DRAG_STEPS = 8

_held = []


def _children(root):
    out = []
    try:
        kids = root.findChildren(QWidget)
    except RuntimeError:
        return out
    for w in kids:
        try:
            w.objectName()
            out.append(w)
        except RuntimeError:
            continue
    return out


def _names_knob(w, name):
    try:
        return ("<b>%s</b>" % name) in (w.toolTip() or "")[:200]
    except RuntimeError:
        return False


def colour_knob_row(name):
    """The row widget of the colour knob with that script name in the one open panel: the row
    holding its colour selector button and a widget whose tooltip names the knob."""
    panel = ds.open_panel()
    if panel is None:
        return None
    _held.append(panel)
    for b in _children(panel):
        if b.objectName() != "ColorSelectorButton":
            continue
        row = b.parentWidget()
        if row is not None and any(_names_knob(w, name) for w in _children(row)):
            _held.extend((b, row))
            return row
    return None


def row_button(row, object_name):
    """The visible button of row with that object name, else any of that name."""
    found = [w for w in _children(row) if w.objectName() == object_name]
    for w in found:
        if w.isVisible():
            _held.append(w)
            return w
    if found:
        _held.append(found[0])
        return found[0]
    return None


def send_key(key, mods=Qt.NoModifier):
    win = ds.main_window()
    QApplication.sendEvent(win, QKeyEvent(QEvent.KeyPress, key, mods))
    QApplication.sendEvent(win, QKeyEvent(QEvent.KeyRelease, key, mods))
    QApplication.processEvents()


def _mouse(kind, global_point, button, buttons):
    win = ds.main_window()
    local = QPointF(win.mapFromGlobal(global_point))
    event = QMouseEvent(kind, local, QPointF(global_point), button, buttons, Qt.NoModifier)
    QApplication.sendEvent(win, event)
    QApplication.processEvents()


def press(global_point):
    _mouse(QEvent.MouseButtonPress, global_point, Qt.LeftButton, Qt.LeftButton)


def drag_to(global_point):
    _mouse(QEvent.MouseMove, global_point, Qt.NoButton, Qt.LeftButton)


def widget_centre(widget):
    return widget.mapToGlobal(QPoint(widget.width() // 2, widget.height() // 2))


def edit_mode_engaged():
    for w in QApplication.allWidgets():
        try:
            if w.objectName() == "ColorEditModeButton" and w.isChecked():
                return True
        except RuntimeError:
            continue
    return False


def viewer_gl():
    visible = [w for w in gt.widgets_of("ViewerGL") if w.isVisible()]
    if visible:
        _held.append(visible[0])
        return visible[0]
    return None


def edit_mode_stroke(knob, key, start_of, drag_step):
    """Engages Edit Mode on the colour knob from its row's button, picks the kind with key and
    leaves a press at start_of(viewer GL widget) and a drag held, so the reveal and hint block
    show at the press point. A generator for gt.run()."""
    ok = yield ("until", lambda: colour_knob_row(knob) is not None, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the panel shows the %s row" % knob)
    button = row_button(colour_knob_row(knob), "ColorEditModeButton")
    gt.require(button is not None, "the %s row has an Edit Mode button" % knob)
    button.click()
    ok = yield ("until", edit_mode_engaged, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the Edit Mode button engages Edit Mode on %s" % knob)
    send_key(key)
    yield ("sleep", STEP_MS)

    gl = viewer_gl()
    gt.require(gl is not None, "the viewer is visible")
    start = start_of(gl)
    QCursor.setPos(start)
    yield ("sleep", STEP_MS)
    press(start)
    yield ("sleep", STEP_MS)
    for k in range(1, DRAG_STEPS + 1):
        drag_to(QPoint(start.x() + drag_step[0] * k, start.y() + drag_step[1] * k))
    ok = yield ("until", lambda: len(ds.floating_windows()) > 0, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the Edit Mode disc shows during the stroke")
    yield from ds.wait_for_viewer()


def scene_view():
    views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
    if views:
        _held.append(views[0])
        return views[0]
    return None


def scene_drawn():
    v = scene_view()
    return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
            and not v.property("natronSceneError"))


def scene_error():
    v = scene_view()
    return v.property("natronSceneError") if v is not None else None


def show_scene():
    """Waits for the 3D view to draw the viewed scene and frames it. A generator for gt.run()."""
    ok = yield ("until", scene_drawn, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the 3D view draws the scene (%r)" % (scene_error(),))
    QMetaObject.invokeMethod(scene_view(), "frameScene")
    QApplication.processEvents()
    ok = yield ("until", lambda: scene_view() is not None and scene_view().property("natronSceneFramedBounds") is not None,
                ds.POLL_TIMEOUT_S)
    gt.require(ok, "the 3D view frames the scene")
    ok = yield ("until", scene_drawn, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the 3D view draws the framed scene (%r)" % (scene_error(),))


def ancestor_of_class(widget, name):
    w = widget.parentWidget() if widget is not None else None
    while w is not None and gt.class_name(w) != name:
        w = w.parentWidget()
    if w is not None:
        _held.append(w)
    return w


def dock_beside_viewer(app, tab_name, shown):
    """Splits the Viewer's pane and moves the panel tab_name into the new half: a hidden panel
    defers reading its contents, and the default layout docks these panels nowhere. A generator
    for gt.run(); shown() tells when the panel is up."""
    anchor = scene_view() or viewer_gl()
    home = ancestor_of_class(anchor, "TabWidget")
    gt.require(home is not None, "the viewer is in a pane")
    split = app.getTabWidget(home.objectName()).splitHorizontally()
    gt.require(split is not None, "split the viewer's pane")
    gt.require(app.moveTab(tab_name, split), "move the %s panel beside the viewer" % tab_name)
    ok = yield ("until", shown, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the %s panel shows" % tab_name)


_PROPERTIES_BIN_NAMES = ("propertiesBinWrapper", "PropertiesBinClearAllButton", "_propertiesContainer")


def right_pane():
    """The pane holding the Properties panel: full height, and empty once the panels are closed."""
    # PropertiesBinWrapper has no Q_OBJECT, so its meta-object class name is QWidget, and builds
    # older than its object name only name its children.
    bins = [w for w in QApplication.allWidgets() if _is_properties_bin(w)]
    return ancestor_of_class(bins[0], "TabWidget") if bins else None


def _is_properties_bin(w):
    try:
        return w.objectName() in _PROPERTIES_BIN_NAMES and w.isVisible()
    except RuntimeError:
        return False


def dock_in_right_pane(app, tab_names, widget):
    """Moves the first of tab_names that names a tab into the Properties pane, for a graph too tall
    for the strip under the viewer: a 3D view's side bars keep that strip short. A generator for
    gt.run(); widget() returns the moved panel's widget."""
    pane = right_pane()
    gt.require(pane is not None, "the Properties panel is in a visible pane")
    target = app.getTabWidget(pane.objectName())
    gt.require(target is not None, "the Properties pane has a Python handle")
    gt.require(any(app.moveTab(name, target) for name in tab_names),
               "move one of the tabs %r into the Properties pane" % (list(tab_names),))

    def docked():
        w = widget()
        home = ancestor_of_class(w, "TabWidget") if w is not None else None
        return home is not None and home.objectName() == pane.objectName() and w.isVisible()
    ok = yield ("until", docked, ds.POLL_TIMEOUT_S)
    gt.require(ok, "the moved panel shows in the Properties pane")


def fit_nodes(graph, nodes, most=1.0, margin=0.9, label=0):
    """Centres graph on nodes at the largest zoom, up to most, that fits them in its viewport, with
    label scene units kept free right of the rightmost node for the name drawn beside it."""
    xs = [n.getPosition()[0] for n in nodes] + [n.getPosition()[0] + n.getSize()[0] + label for n in nodes]
    ys = [n.getPosition()[1] for n in nodes] + [n.getPosition()[1] + n.getSize()[1] for n in nodes]
    viewport = graph.viewport()
    zoom = min(most, margin * viewport.width() / max(1.0, max(xs) - min(xs)),
               margin * viewport.height() / max(1.0, max(ys) - min(ys)))
    show_nodes(graph, nodes, zoom, label)
    return zoom


def node_centre(node):
    x, y = node.getPosition()[0:2]
    w, h = node.getSize()[0:2]
    return (x + w / 2.0, y + h / 2.0)


def graph_mouse(graph, kind, scene_pos, button, buttons, mods=Qt.NoModifier):
    """A mouse event at scene_pos on the node graph's viewport."""
    p = QPointF(graph.mapFromScene(QPointF(scene_pos[0], scene_pos[1])))
    viewport = graph.viewport()
    _held.extend((graph, viewport))
    QApplication.sendEvent(viewport, QMouseEvent(kind, p, viewport.mapToGlobal(p), button, buttons, mods))
    QApplication.processEvents()


def graph_key(graph, kind, key, mods):
    QApplication.sendEvent(graph, QKeyEvent(kind, key, mods))
    QApplication.processEvents()


def show_nodes(graph, nodes, zoom, label=0):
    """Centres the node graph on nodes at zoom, counting label scene units right of each node."""
    xs = [n.getPosition()[0] for n in nodes] + [n.getPosition()[0] + n.getSize()[0] + label for n in nodes]
    ys = [n.getPosition()[1] for n in nodes] + [n.getPosition()[1] + n.getSize()[1] for n in nodes]
    graph.resetTransform()
    graph.scale(zoom, zoom)
    graph.centerOn((min(xs) + max(xs)) / 2.0, (min(ys) + max(ys)) / 2.0)
    QApplication.processEvents()


def transformed_pair(app, x=0, row=120, column=220):
    """USDCube "Box" and USDSphere "Ball", each under a USDXformPrim ("Left", "Right") moved
    apart, into a USDMerge the Viewer shows; returns the merge. The stage then holds /Left/Box
    and /Right/Ball."""
    cube = ds.create(app, "USDCube", x, 0, name="Box")
    sphere = ds.create(app, "USDSphere", x + column, 0, name="Ball")
    left = ds.create(app, "USDXformPrim", x, row, name="Left")
    ds.connect(left, 0, cube)
    ds.param(left, "translate").set(-1.5, 0.0, 0.0)
    right = ds.create(app, "USDXformPrim", x + column, row, name="Right")
    ds.connect(right, 0, sphere)
    ds.param(right, "translate").set(1.5, 0.0, 0.0)
    merge = ds.create(app, "USDMerge", x + column // 2, 2 * row)
    ds.connect(merge, 0, left)
    ds.connect(merge, 1, right)
    viewer = ds.viewer(app, merge)
    viewer.setPosition(x + column // 2, 3 * row)
    return merge


def play_to(app, last_frame):
    """Shows frames 1 to last_frame in turn, as a simulation reads each frame from the one
    before; each waits until the 3D view has synced after the frame was asked for. A generator
    for gt.run()."""
    viewer = app.getViewer("Viewer1")
    gt.require(viewer is not None, "the Viewer has a Python handle")
    for frame in range(1, last_frame + 1):
        asked_ms = int(time.time() * 1000)
        viewer.seek(frame)

        def shown():
            v = scene_view()
            return (app.timelineGetTime() == frame and v is not None
                    and (v.property("natronSceneSyncedAtMs") or 0) >= asked_ms and scene_drawn())
        ok = yield ("until", shown, ds.POLL_TIMEOUT_S)
        gt.require(ok, "the 3D view shows frame %d (%r)" % (frame, scene_error()))
