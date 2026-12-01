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
  - the scene view shows the output with no error.

The GeoTransform's translate is set through its knob, not by dragging its handle in the viewer.

Shots: m612-usdgeomodify-inside.png (the node's graph with the GeoTransform) and
m612-usdgeomodify-moved.png (the scene view after the move).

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
"""

try:
    from PySide6.QtCore import QItemSelectionModel, QModelIndex, Qt
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView, QTreeView
    from pxr import Usd, UsdGeom

    import NatronEngine
    from guitest import OUT, check, finish, plugin_problem, report, require, run, shot, viewer_up, widgets_of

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
    # Kept for the whole run: the child wrappers die with their parent wrapper.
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

    def go_inside(group):
        """Makes the group's graph the current tab of the pane holding it."""
        graph = group_graph(group)
        require(graph is not None, "the node has its own graph")
        pane = ancestor_of_class(graph, "TabWidget")
        require(pane is not None, "the node's graph is in a pane")
        tabs = app.getTabWidget(pane.objectName())
        require(tabs is not None, "the pane holding the node's graph is scriptable")
        for i in range(tabs.count()):
            tabs.setCurrentIndex(i)
            if tabs.currentWidget() is graph or (tabs.currentWidget() is not None
                                                 and tabs.currentWidget().objectName() == graph.objectName()):
                break
        ok = yield ("until", lambda: graph.isVisible(), POLL_TIMEOUT_S)
        check(ok, "going inside shows the node's graph")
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

    def steps():
        require(connect_viewer(usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        before = read_stage(usd)
        require(before is not None, "the USDRead's scene is written")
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

        unchanged = read_stage(modify)
        a_same = world_range(unchanged, PRIM_A)
        check(a_same is not None and near(a_same.GetMin()[0], a_before.GetMin()[0])
              and near(a_same.GetMax()[0], a_before.GetMax()[0]),
              "with nothing inside, /World/a keeps its world bounds")

        graph = yield from go_inside(modify)
        source = inner(modify, "Input")
        output = inner(modify, "Output")
        require(source is not None and output is not None, "the node's Input and Output exist")
        move = make("GeoTransform", 0, 300, modify)
        require(move.connectInput(0, source), "connect the Input into the GeoTransform")
        output.disconnectInput(0)
        require(output.connectInput(0, move), "connect the GeoTransform into the Output")
        move.getParam("translate").set(MOVE_X, 0.0, 0.0)
        yield ("sleep", SETTLE_MS)
        if graph is not None:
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

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
