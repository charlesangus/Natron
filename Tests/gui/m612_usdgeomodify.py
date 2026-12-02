"""USDGeoModify: created from a scene selection, edited inside with a GeoTransform.

Graph: USDRead(a .usda written by the script) -> Viewer1, with the Scene Graph panel docked beside the
viewer. The stage has /World, moved to z = 2, holding two quads, /World/a (x 0 to 1) and /World/b
(x 3 to 4). The output stage is read by flattening it to a .usda through a probe USDWrite and opening
it with pxr.

Checks:
  - with /World/a selected in the panel's tree, Tab on the tree offers USDGeoModify, and choosing it
    creates one between the USDRead and the Viewer with Primitives set to /World/a;
  - the node's graph has the fixed Scene, Input, Output and GroupOutput nodes, and going inside shows
    it in the graph's pane;
  - with nothing between Input and Output, /World/a's world bounds are unchanged;
  - with a GeoTransform inside, between Input and Output, moving +1 in X, /World/a is still at its
    original path, its world bounds moved by 1 in X, /World still has its own transform and /World/b
    did not move;
  - the scene view shows the output with no error;
  - viewing the GeoTransform inside, with Show Stage In Geometry on, the view also draws the rest of
    the stage: in the front view, framed, a row across the quads crosses two quads of one width each,
    one unit apart, so /World/a is drawn once, at its moved place, and /World/b around it;
  - a click on /World/b selects nothing, and a click on /World/a selects a prim that is not /World/b;
  - the stage's camera /cam is listed under Look Through, and looking through it works;
  - with Show Stage In Geometry off, only the moved quad is drawn and /cam is not listed.
  - with a GeoDelete after the GeoTransform deleting every primitive, viewing it inside draws /World/b
    alone, since /World/a is deactivated; turning the node's Deactivate Removed Primitives off lists
    /World/a in the view's stage again and, framed, draws it kept at its unmoved place, and turning
    it back on removes it again.

The GeoTransform's translate is set through its knob, not by dragging its handle in the viewer. The
quads are found in the view's framebuffer as runs of pixels that differ from its corner, since there
is no Python access to the view's camera.

Shots: m612-usdgeomodify-inside.png (the node's graph with the GeoTransform),
m612-usdgeomodify-moved.png (the scene view after the move), m612-usdgeomodify-context.png (the
GeoTransform viewed with the stage around it), m612-usdgeomodify-no-context.png (the same with
Show Stage In Geometry off), m612-usdgeomodify-deleted.png (the GeoDelete viewed) and
m612-usdgeomodify-deleted-kept.png (the same with Deactivate Removed Primitives off).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 20.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 400
EPS = 1e-4
WORLD = "/World"
PRIM_A = "/World/a"
PRIM_B = "/World/b"
PLUGIN_ID = "USDGeoModify"
FIXED_NODES = ("Scene", "Input", "Output", "GroupOutput")
MOVE_X = 1.0
CAMERA = "/cam"
SHOW_STAGE = "showStageInGeometry"
DEACTIVATE = "deactivateRemovedPrimitives"
DEFAULT_NAVIGATION_PRESET = 0
PICK_TIMEOUT_S = 3.0
HUD_MARGIN = 28
MIN_RUN_PX = 4

STAGE = """#usda 1.0
(
    defaultPrim = "World"
    upAxis = "Y"
)

def Xform "World"
{
    double3 xformOp:translate = (0, 0, 2)
    uniform token[] xformOpOrder = ["xformOp:translate"]

    def Mesh "a"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
    }

    def Mesh "b"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [(3, 0, 0), (4, 0, 0), (4, 1, 0), (3, 1, 0)]
    }
}

def Camera "cam"
{
    double3 xformOp:translate = (2.5, 4, 10)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
"""

try:
    from PySide6.QtCore import QEvent, QItemSelectionModel, QMetaObject, QModelIndex, QPoint, QPointF, Qt, QTimer
    from PySide6.QtGui import QContextMenuEvent, QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QTreeView
    from pxr import Usd, UsdGeom

    import NatronEngine
    import shiboken6
    from guitest import (OUT, check, finish, menu_of, plugin_problem, report, require, run, shot, viewer_up,
                         widgets_of)

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(DEFAULT_NAVIGATION_PRESET)

    PATH_ROLE = Qt.UserRole + 1

    work_dir = os.path.join(OUT, "work")
    if not os.path.isdir(work_dir):
        os.makedirs(work_dir)
    scene_path = os.path.join(work_dir, "m612-stage.usda")
    with open(scene_path, "w") as f:
        f.write(STAGE)

    props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(False)}

    def make(plugin_id, x, y, group=None):
        node = app.createNode(plugin_id, -1, group, props)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    usd = make("USDRead", 0, 0)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 300)
    probe = make("USDWrite", 300, 300)
    counter = [0]

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def panel():
        panels = widgets_of("SceneGraphPanel")
        return hold(panels[0]) if panels else None

    def tree():
        p = panel()
        try:
            return hold(p.findChild(QTreeView, "sceneGraphTree")) if p is not None else None
        except RuntimeError:
            return None

    def rows(parent=QModelIndex()):
        t = tree()
        try:
            m = hold(t.model()) if t is not None else None
        except RuntimeError:
            m = None
        if m is None:
            return []
        try:
            while m.canFetchMore(parent):
                m.fetchMore(parent)
            return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]
        except RuntimeError:
            return []

    def row_of(path, parent=QModelIndex()):
        for index in rows(parent):
            if str(index.data(PATH_ROLE)) == path:
                return index
        return QModelIndex()

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def connect_viewer(node):
        viewer.disconnectInput(0)
        return viewer.connectInput(0, node)

    def input_name(node, i=0):
        inp = node.getInput(i) if node is not None else None
        return inp.getScriptName() if inp is not None else None

    def script_names():
        return set(n.getScriptName() for n in app.getChildren())

    def select(path):
        ok = yield ("until", lambda: row_of(path, row_of(WORLD)).isValid(), POLL_TIMEOUT_S)
        require(ok, "the tree lists " + path)
        selection = tree().selectionModel()
        selection.clearSelection()
        index = row_of(path, row_of(WORLD))
        selection.select(index, QItemSelectionModel.Select | QItemSelectionModel.Rows)
        selection.setCurrentIndex(index, QItemSelectionModel.NoUpdate)
        QApplication.processEvents()

    def create_from_menu(widget, plugin_id):
        """Presses Tab on widget and chooses plugin_id; the node created, or None."""
        names = script_names()
        widget.activateWindow()
        widget.setFocus()
        QApplication.processEvents()
        QTest.keyClick(widget, Qt.Key_Tab)
        ok = yield ("until", lambda: any(d.isVisible() for d in widgets_of("TabTabTabWidget")), POLL_TIMEOUT_S)
        if not check(ok, "Tab on the tree opens the tab menu"):
            return None
        popup = next(d for d in widgets_of("TabTabTabWidget") if d.isVisible())
        line_edit = popup.findChildren(QLineEdit)[0]
        list_view = popup.findChildren(QListView)[0]
        line_edit.setText(plugin_id)
        QApplication.processEvents()
        model = list_view.model()
        entries = [str(model.index(r, 0).data()) for r in range(model.rowCount())]
        row = next((r for r, e in enumerate(entries) if e.split("[")[0].strip() == plugin_id), -1)
        if not check(row >= 0, "the menu offers %s (got %r)" % (plugin_id, entries)):
            QTest.keyClick(popup, Qt.Key_Escape)
            return None
        list_view.setCurrentIndex(model.index(row, 0))
        QTest.keyClick(line_edit, Qt.Key_Return)
        ok = yield ("until", lambda: len(script_names() - names) > 0, POLL_TIMEOUT_S)
        if not ok:
            return None
        return next(n for n in app.getChildren() if n.getScriptName() not in names)

    def inner(group, name):
        return next((n for n in group.getChildren() if n.getScriptName() == name), None)

    def group_graph(group):
        graphs = [g for g in widgets_of("NodeGraph") if g.objectName() == group.getLabel()]
        return hold(graphs[-1]) if graphs else None

    def same(a, b):
        try:
            return a is not None and b is not None and shiboken6.getCppPointer(a) == shiboken6.getCppPointer(b)
        except (RuntimeError, TypeError):
            return False

    def describe(w):
        if w is None:
            return "None"
        return "%s %r" % (w.metaObject().className().split("::")[-1], w.objectName())

    def diagnose(why):
        """Writes the node graphs and the panes to the results, so a failed step explains itself."""
        try:
            report("INFO %s" % why)
            for g in widgets_of("NodeGraph"):
                pane = ancestor_of_class(g, "TabWidget")
                current = None
                if pane is not None:
                    tabs = app.getTabWidget(pane.objectName())
                    if tabs is not None and tabs.getCurrentIndex() >= 0:
                        current = tabs.getTabLabel(tabs.getCurrentIndex())
                hidden = []
                w = g
                while w is not None:
                    if w.isHidden():
                        hidden.append(describe(w))
                    w = w.parentWidget()
                report("INFO NodeGraph %r visible=%s focus=%s parent=%s pane=%s pane visible=%s "
                       "pane current tab=%r hidden ancestors=%r"
                       % (g.objectName(), g.isVisible(), g.hasFocus(), describe(g.parentWidget()), describe(pane),
                          pane.isVisible() if pane is not None else None, current, hidden))
            for pane in widgets_of("TabWidget"):
                tabs = app.getTabWidget(pane.objectName())
                if tabs is None:
                    report("INFO pane %r visible=%s is not scriptable" % (pane.objectName(), pane.isVisible()))
                    continue
                labels = [tabs.getTabLabel(i) for i in range(tabs.count())]
                report("INFO pane %r visible=%s window=%s tabs=%r current=%d (%s)"
                       % (pane.objectName(), pane.isVisible(), describe(pane.window()), labels,
                          tabs.getCurrentIndex(), describe(tabs.currentWidget())))
        except Exception:
            report("INFO diagnosis failed: " + traceback.format_exc().replace("\n", " | "))

    def need(ok, label):
        if not ok:
            diagnose("before failing: " + label)
        require(ok, label)

    def bring_forward(widget):
        """Makes widget the current tab of the pane holding it; whether it is shown."""
        pane = ancestor_of_class(widget, "TabWidget")
        tabs = app.getTabWidget(pane.objectName()) if pane is not None else None
        if tabs is None:
            return False
        if not widget.isVisible():
            for i in range(tabs.count()):
                tabs.setCurrentIndex(i)
                if same(tabs.currentWidget(), widget):
                    break
            QApplication.processEvents()
        return widget.isVisible()

    def go_inside(group):
        """Shift-double-clicks the group in the main node graph and waits for its graph to show."""
        graph = group_graph(group)
        need(graph is not None, "the node has its own graph")
        roots = [g for g in widgets_of("NodeGraph") if not g.objectName()]
        need(roots, "the main node graph exists")
        root = hold(roots[0])
        need(ancestor_of_class(root, "TabWidget") is not None, "the main node graph is in a pane")
        bring_forward(root)
        ok = yield ("until", lambda: root.isVisible(), POLL_TIMEOUT_S)
        need(ok, "the main node graph is shown")
        # A group made outside the node graph gets no pane; the double-click handler appends its
        # graph beside the graph that last took focus, which a synthetic event does not give.
        main = root.window()
        main.activateWindow()
        main.raise_()
        root.setFocus()
        ok = yield ("until", lambda: root.hasFocus(), POLL_TIMEOUT_S)
        need(ok, "the main node graph takes focus")
        QMetaObject.invokeMethod(root, "centerOnAllNodes")
        QApplication.processEvents()
        x, y = group.getPosition()
        w, h = group.getSize()
        at = root.mapFromScene(QPointF(x + w / 2.0, y + h / 2.0))
        port = root.viewport()
        QApplication.sendEvent(port, QMouseEvent(QEvent.MouseButtonDblClick, QPointF(at),
                                                 QPointF(port.mapToGlobal(at)), Qt.LeftButton, Qt.LeftButton,
                                                 Qt.ShiftModifier))
        QApplication.processEvents()
        ok = yield ("until", lambda: ancestor_of_class(graph, "TabWidget") is not None and graph.isVisible(),
                    POLL_TIMEOUT_S)
        need(ok, "shift-double-click opens the node's graph in a pane")
        return graph

    def read_stage(node):
        """Flattens node's output to a fresh .usda and opens it with pxr. Blocks the main thread."""
        counter[0] += 1
        path = os.path.join(work_dir, "m612-out%d.usda" % counter[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, node), "connect the probe writer to " + node.getScriptName())
        probe.getParam("filename").setValue(path)
        probe.getParam("exportMode").setValue(1)  # flattened
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def world_range(stage, path):
        prim = stage.GetPrimAtPath(path) if stage is not None else None
        if prim is None or not prim.IsValid():
            return None
        cache = UsdGeom.BBoxCache(Usd.TimeCode.Default(), [UsdGeom.Tokens.default_])
        return cache.ComputeWorldBound(prim).ComputeAlignedRange()

    def world_translate(stage):
        prim = stage.GetPrimAtPath(WORLD) if stage is not None else None
        if prim is None or not prim.IsValid():
            return None
        return UsdGeom.Xformable(prim).ComputeLocalToWorldTransform(Usd.TimeCode.Default()).ExtractTranslation()

    def near(a, b):
        return abs(a - b) < EPS

    # ---- the view's pixels, clicks and context menu ---------------------------------------------
    def framebuffer():
        v = view()
        if v is None:
            return None
        image = v.grab().toImage()
        if image.isNull():
            origin = v.mapToGlobal(QPoint(0, 0))
            image = QGuiApplication.primaryScreen().grabWindow(0, origin.x(), origin.y(), v.width(), v.height()).toImage()
        return image

    def wide_runs(image, y, background):
        """The [start, end) spans of row y that differ from the background, MIN_RUN_PX wide or more."""
        runs, start = [], None
        for x in range(image.width()):
            inside = image.pixel(x, y) != background
            if inside and start is None:
                start = x
            elif not inside and start is not None:
                if x - start >= MIN_RUN_PX:
                    runs.append((start, x))
                start = None
        if start is not None and image.width() - start >= MIN_RUN_PX:
            runs.append((start, image.width()))
        return runs

    def rows_by_count():
        """Per number of wide runs, the rows that have that many, as (y, runs)."""
        image = framebuffer()
        found = {}
        if image is None or image.isNull():
            return found
        background = image.pixel(2, 2)
        for y in range(HUD_MARGIN, image.height() - HUD_MARGIN, 2):
            runs = wide_runs(image, y, background)
            found.setdefault(len(runs), []).append((y, runs))
        return found

    def two_quads():
        """The middle row crossing exactly two quads, as (y, runs), or None."""
        rows = rows_by_count().get(2, [])
        return rows[len(rows) // 2] if rows else None

    def one_quad_only():
        rows = rows_by_count()
        return not rows.get(2) and bool(rows.get(1))

    def prop(name, default=None):
        v = view()
        value = v.property(name) if v is not None else None
        return default if value is None else value

    def selection():
        return [str(p) for p in (prop("natronSceneSelection") or [])]

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def mouse(v, kind, pos, button, buttons):
        QApplication.sendEvent(v, QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, Qt.NoModifier))

    def click(pos):
        v = view()
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton)
        QApplication.processEvents()

    def key(k):
        v = view()
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k)
        QApplication.processEvents()

    def open_menu(v):
        state = {}

        def go():
            centre = v.rect().center()
            QApplication.sendEvent(v, QContextMenuEvent(QContextMenuEvent.Keyboard, centre, v.mapToGlobal(centre), Qt.NoModifier))
            state["closed"] = True

        QTimer.singleShot(0, go)
        return state

    def close_menus():
        for _ in range(4):
            popup = QApplication.activePopupWidget()
            if popup is None:
                return
            QTest.keyClick(popup, Qt.Key_Escape)
            QApplication.processEvents()

    def look_through_menu(popup):
        for a in popup.actions():
            if a.text().replace("&", "") == "Look Through":
                return menu_of(a)
        return None

    def look_through_entries(trigger=None):
        """The entries of the context menu's Look Through submenu; triggers the one labelled trigger,
        if given. The menu runs modally from a timer, so the steps keep polling and close it."""
        state = open_menu(view())
        ok = yield ("until", lambda: QApplication.activePopupWidget() is not None, POLL_TIMEOUT_S)
        entries = []
        if check(ok, "the scene view's context menu opens"):
            popup = hold(QApplication.activePopupWidget())
            sub = hold(look_through_menu(popup))
            if check(sub is not None, "the context menu has a Look Through submenu"):
                actions = [a for a in sub.actions() if a.text()]
                entries = [a.text().replace("&", "") for a in actions]
                chosen = next((a for a in actions if a.text().replace("&", "") == trigger), None)
                if chosen is not None:
                    chosen.trigger()
                    QApplication.processEvents()
        close_menus()
        yield ("until", lambda: state.get("closed", False), POLL_TIMEOUT_S)
        return entries

    def show_inside(node, group):
        """Points a viewer at node, inside group: the top-level Viewer if it takes the connection,
        otherwise a Viewer made inside the group."""
        viewer.disconnectInput(0)
        if viewer.connectInput(0, node):
            return True
        inner_viewer = app.createNode("Viewer", -1, group)
        return inner_viewer is not None and inner_viewer.connectInput(0, node)

    def context_section(modify, move):
        """The GeoTransform inside viewed with and without the rest of the stage around it."""
        show_stage = modify.getParam(SHOW_STAGE)
        require(show_stage is not None, "the USDGeoModify has a %s knob" % SHOW_STAGE)
        check(bool(show_stage.getValue()), "Show Stage In Geometry is on by default")
        require(show_inside(move, modify), "a viewer shows the GeoTransform inside")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the view inside draws with no error (%r)" % (prop("natronSceneError"),))
        key(Qt.Key_Z)
        yield ("until", lambda: prop("natronSceneViewMode") == "front", PICK_TIMEOUT_S)
        key(Qt.Key_A)
        yield settle()

        ok = yield ("until", lambda: two_quads() is not None, POLL_TIMEOUT_S)
        shot("m612-usdgeomodify-context.png")
        if check(ok, "the view inside draws the moved quad and the rest of the stage around it"):
            y, runs = two_quads()
            (a0, a1), (b0, b1) = runs
            wa, wb, gap = a1 - a0, b1 - b0, b0 - a1
            report("NOTE row %d: /World/a %r, /World/b %r" % (y, (a0, a1), (b0, b1)))
            check(abs(wa - wb) <= 0.25 * max(wa, wb),
                  "/World/a is drawn once, as wide as /World/b (%d px and %d px)" % (wa, wb))
            check(0.5 * wb <= gap <= 1.5 * wb,
                  "/World/a is drawn at its moved place, one unit from /World/b (gap %d px, unit %d px)" % (gap, wb))

            click(QPoint((b0 + b1) // 2, y))
            yield ("sleep", int(PICK_TIMEOUT_S * 1000))
            check(not selection(), "a click on /World/b, which is context, selects nothing (got %r)" % (selection(),))
            click(QPoint((a0 + a1) // 2, y))
            ok = yield ("until", lambda: bool(selection()), PICK_TIMEOUT_S)
            check(ok and PRIM_B not in selection(),
                  "a click on the moved /World/a selects it, not /World/b (got %r)" % (selection(),))

        entries = yield from look_through_entries(CAMERA)
        check(CAMERA in entries, "Look Through lists the stage's camera %s (got %r)" % (CAMERA, entries))
        ok = yield ("until", lambda: str(prop("natronSceneLookThrough", "")) == CAMERA, POLL_TIMEOUT_S)
        check(ok, "the view looks through %s (got %r)" % (CAMERA, prop("natronSceneLookThrough")))
        yield from look_through_entries("Free Camera")
        ok = yield ("until", lambda: not prop("natronSceneLookThrough", ""), POLL_TIMEOUT_S)
        check(ok, "the view is back on its free camera")

        show_stage.setValue(False)
        ok = yield ("until", lambda: scene_drawn() and one_quad_only(), POLL_TIMEOUT_S)
        shot("m612-usdgeomodify-no-context.png")
        check(ok, "with Show Stage In Geometry off, the view inside draws the moved quad alone")
        entries = yield from look_through_entries()
        check(CAMERA not in entries, "with it off, Look Through does not list %s (got %r)" % (CAMERA, entries))
        show_stage.setValue(True)
        ok = yield ("until", lambda: two_quads() is not None, POLL_TIMEOUT_S)
        check(ok, "turning Show Stage In Geometry back on draws the stage around the quad again")

    def deactivate_section(modify, move):
        """A viewer inside follows Deactivate Removed Primitives, a control the viewed node's
        hash does not depend on."""
        deactivate = modify.getParam(DEACTIVATE)
        require(deactivate is not None, "the USDGeoModify has a %s knob" % DEACTIVATE)
        output = inner(modify, "Output")
        delete = make("GeoDelete", 0, 400, modify)
        require(delete.connectInput(0, move), "connect the GeoTransform into a GeoDelete")
        output.disconnectInput(0)
        require(output.connectInput(0, delete), "connect the GeoDelete into the Output")
        delete.getParam("groupType").setValue(1)
        delete.getParam("group").setValue("*")
        require(show_inside(delete, modify), "a viewer shows the GeoDelete inside")
        ok = yield ("until", lambda: scene_drawn() and one_quad_only(), POLL_TIMEOUT_S)
        shot("m612-usdgeomodify-deleted.png")
        check(ok, "with /World/a deleted inside and deactivated, the view inside draws /World/b alone")

        deactivate.setValue(False)
        ok = yield ("until", lambda: row_of(PRIM_A, row_of(WORLD)).isValid() and scene_drawn(), POLL_TIMEOUT_S)
        check(ok, "turning Deactivate Removed Primitives off lists /World/a in the view's stage again")
        # The kept /World/a is the input's, unmoved, so it lies outside the range framed around
        # the moved one; reframing again covers a view that had not synced yet on the first press.
        ok = False
        for _ in range(5):
            key(Qt.Key_A)
            yield settle()
            ok = yield ("until", lambda: two_quads() is not None, PICK_TIMEOUT_S)
            if ok:
                break
        shot("m612-usdgeomodify-deleted-kept.png")
        check(ok, "turning Deactivate Removed Primitives off redraws the view inside with /World/a kept")
        deactivate.setValue(True)
        ok = yield ("until", lambda: scene_drawn() and one_quad_only(), POLL_TIMEOUT_S)
        check(ok, "turning it back on redraws the view inside without /World/a")

        output.disconnectInput(0)
        require(output.connectInput(0, move), "connect the GeoTransform back into the Output")

    def steps():
        require(connect_viewer(usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        # Read from the file, not rendered: a finished render brings the Progress panel to the front
        # of the main node graph's pane, which going inside needs shown.
        before = Usd.Stage.Open(scene_path)
        require(before is not None, "the input stage opens")
        a_before = world_range(before, PRIM_A)
        b_before = world_range(before, PRIM_B)
        require(a_before is not None and b_before is not None, "the input stage has /World/a and /World/b")

        # A hidden Scene Graph panel defers reading its rows, and the default layout docks it nowhere.
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: panel().isVisible() and tree() is not None, POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel shows its tree")
        yield from select(PRIM_A)

        modify = yield from create_from_menu(tree(), PLUGIN_ID)
        require(modify is not None and modify.getPluginID() == PLUGIN_ID, "a USDGeoModify is created")
        check(str(modify.getParam("primitives").getValue()).strip() == PRIM_A,
              "Primitives holds the selection (got %r)" % (modify.getParam("primitives").getValue(),))
        check(input_name(modify) == usd.getScriptName(), "the USDGeoModify reads the USDRead")
        check(input_name(viewer) == modify.getScriptName(), "the Viewer shows the USDGeoModify")
        for name in FIXED_NODES:
            check(inner(modify, name) is not None, "the node holds its fixed %s node" % name)

        graph = yield from go_inside(modify)

        unchanged = read_stage(modify)
        a_same = world_range(unchanged, PRIM_A)
        check(a_same is not None and near(a_same.GetMin()[0], a_before.GetMin()[0])
              and near(a_same.GetMax()[0], a_before.GetMax()[0]),
              "with nothing inside, /World/a keeps its world bounds")

        source = inner(modify, "Input")
        output = inner(modify, "Output")
        require(source is not None and output is not None, "the node's Input and Output exist")
        move = make("GeoTransform", 0, 300, modify)
        require(move.connectInput(0, source), "connect the Input into the GeoTransform")
        output.disconnectInput(0)
        require(output.connectInput(0, move), "connect the GeoTransform into the Output")
        move.getParam("translate").set(MOVE_X, 0.0, 0.0)
        if not bring_forward(graph):
            diagnose("the node's graph is not shown for m612-usdgeomodify-inside.png")
        yield ("sleep", SETTLE_MS)
        shot("m612-usdgeomodify-inside.png")

        moved = read_stage(modify)
        require(moved is not None, "the USDGeoModify's scene is written")
        prim = moved.GetPrimAtPath(PRIM_A)
        check(prim is not None and prim.IsValid() and prim.IsActive(), "/World/a is still at its original path")
        a_moved = world_range(moved, PRIM_A)
        check(a_moved is not None and near(a_moved.GetMin()[0], a_before.GetMin()[0] + MOVE_X)
              and near(a_moved.GetMax()[0], a_before.GetMax()[0] + MOVE_X),
              "/World/a moved by %g in X (got %r, was %r)" % (MOVE_X, a_moved, a_before))
        b_moved = world_range(moved, PRIM_B)
        check(b_moved is not None and near(b_moved.GetMin()[0], b_before.GetMin()[0]), "/World/b did not move")
        t = world_translate(moved)
        check(t is not None and near(t[0], 0.0) and near(t[1], 0.0) and near(t[2], 2.0),
              "/World keeps its own transform (got %r)" % (t,))

        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok, "the scene view shows the edited scene with no error")
        report("NOTE moved /World/a range %r" % (a_moved,))
        shot("m612-usdgeomodify-moved.png")

        yield from context_section(modify, move)
        yield from deactivate_section(modify, move)
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
