"""A USDPrune pattern naming a collection by %name follows edits to the collection.

Graph: USDSphere1 (/World/ball) and USDCube1 (/World/box) -> USDMerge1 -> USDCollection1 (geo on
/collections) -> USDPrune1 (Prim Pattern %geo) -> Viewer1, with the Scene Graph panel beside the
viewer.
 1. With Includes /World/ball the prune renders without a message and the Scene Graph filter
    //{active:false} lists /World/ball and not /World/box.
 2. Editing the USDCollection's Includes to /World/box, without touching the pattern, makes the
    viewer redraw and the same filter list /World/box and not /World/ball.

Screenshots: usd-collection-refs.png (the prune of /World/ball), usd-collection-refs-edited.png.

Usage: Tests/gui/run-gui-test.sh Tests/gui/usd_collection_refs.py
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 40.0
STARTUP_TIMEOUT_S = 60.0
LOAD_TIMEOUT_S = 120.0
SETTLE_MS = 800
BALL = "/World/ball"
BOX = "/World/box"
FILTER = "//{active:false}"

try:
    import NatronEngine
    from PySide6.QtWidgets import QApplication, QLineEdit, QListView

    import guitest as gt
    from guitest import check, plugin_problem, require, run

    _held = []

    def hold(w):
        """Keeps w's wrapper alive: a child wrapper dies with a temporary parent wrapper."""
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    def make(plugin_id, x, y, props=None):
        node = app.createNode(plugin_id, -1, None, props) if props else app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setPosition(x, y)
        return node

    def param(node, name):
        p = node.getParam(name)
        require(p is not None, "%s has a %s parameter" % (node.getLabel(), name))
        return p

    def message(node):
        return node.getPersistentMessage() or ""

    def view():
        views = [w for w in gt.widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    _found = {}

    def panel():
        if "panel" not in _found:
            panels = gt.widgets_of("SceneGraphPanel")
            if panels:
                _found["panel"] = hold(panels[0])
        return _found.get("panel")

    def child(cls, name):
        if name not in _found:
            p = panel()
            c = hold(p.findChild(cls, name)) if p is not None else None
            if c is None:
                return None
            _found[name] = c
        return _found[name]

    def field():
        return child(QLineEdit, "sceneGraphFilter")

    def results():
        return child(QListView, "sceneGraphResults")

    def result_paths():
        r = results()
        if r is None:
            return []
        m = hold(r.model())
        return sorted(str(m.index(i, 0).data()) for i in range(m.rowCount()))

    def filter_done():
        p = panel()
        return p is not None and not p.property("natronSceneGraphFilterBusy")

    def set_filter(text):
        field().setText(text)
        QApplication.processEvents()

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if w.metaObject().className().split("::")[-1] == name:
                return w
            w = w.parentWidget()
        return None

    def lists(present, absent):
        paths = result_paths()
        return filter_done() and present in paths and absent not in paths

    def synced_at():
        v = view()
        return v.property("natronSceneSyncedAtMs") if v is not None else None

    def steps():
        viewer = app.getNode("Viewer1")
        if viewer is None:
            viewer = app.createNode("Viewer")
        require(viewer is not None, "create the Viewer")
        ok = yield ("until", gt.viewer_up, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        gt.close_all_panels()

        sphere = make("USDSphere", 0, 0)
        param(sphere, "primPath").setValue(BALL)
        cube = make("USDCube", 200, 0)
        param(cube, "primPath").setValue(BOX)
        merge = make("USDMerge", 100, 150)
        require(merge.connectInput(0, sphere) and merge.connectInput(1, cube), "merge the sphere and the cube")
        node = make("USDCollection", 100, 300)
        require(node.connectInput(0, merge), "connect the merge to USDCollection")
        param(node, "collectionName").setValue("geo")
        param(node, "primPath").setValue("/collections")
        param(node, "includes").setValue(BALL)
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        prune = make("USDPrune", 100, 450, props)
        require(prune.connectInput(0, node), "connect USDCollection to USDPrune")
        param(prune, "primPattern").setValue("%geo")
        require(viewer.connectInput(0, prune), "view USDPrune")

        gt.section("prune by collection")
        ok = yield ("until", scene_drawn, LOAD_TIMEOUT_S)
        require(ok, "the scene view shows the scene")
        check(message(node) == "", "the collection renders without a message (%r)" % (message(node),))
        check(message(prune) == "", "the prune renders without a message (%r)" % (message(prune),))
        require(panel() is not None, "the Scene Graph panel exists")
        home = ancestor_of_class(view(), "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        require(field() is not None and results() is not None, "the panel has its filter field and results list")
        set_filter(FILTER)
        ok = yield ("until", lambda: lists(BALL, BOX), POLL_TIMEOUT_S)
        check(ok, "%s lists %s and not %s (got %r)" % (FILTER, BALL, BOX, result_paths()))
        yield ("sleep", SETTLE_MS)
        gt.shot("usd-collection-refs.png")

        gt.section("edit the collection")
        before = synced_at()
        param(node, "includes").setValue(BOX)
        ok = yield ("until", lambda: lists(BOX, BALL), POLL_TIMEOUT_S)
        check(ok, "after the edit %s lists %s and not %s (got %r)" % (FILTER, BOX, BALL, result_paths()))
        check(str(param(prune, "primPattern").getValue()) == "%geo", "the prune's pattern is untouched")
        ok = yield ("until", lambda: scene_drawn() and synced_at() != before, POLL_TIMEOUT_S)
        check(ok, "the viewer redraws the edited scene (synced at %r, was %r)" % (synced_at(), before))
        check(message(prune) == "", "the prune still renders without a message (%r)" % (message(prune),))
        yield ("sleep", SETTLE_MS)
        gt.shot("usd-collection-refs-edited.png")
        gt.finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        gt.finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
