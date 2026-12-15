"""The polygon budget over native geometry drawn by Storm: each partition of the geometry is a unit the
budget weighs and, over the limit, boxes like a stage gprim.

Graph: GeoPrimitive Cube (subdivided cube) -> Viewer1, on Storm. natronSceneBudget carries
nativeUnits (the units for the geometry's partitions), demoted and demotedPaths (while
natronSceneRecordBudget is set); natronSceneBoxes lists the budget boxes drawn (path, kind, ...)
while natronSceneRecordBoxes is set. The script checks:
  - the default limit leaves the cube whole and counts it as at least one native unit;
  - a Polygon Limit far under its faces demotes it and draws a budget box at its path;
  - Polygon Budget off clears the budget: nothing demoted, no box drawn.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
STORM_ID = "HdStormRendererPlugin"
CUBE = 2
SUBDIVISIONS = 20
TINY_LIMIT = 100
BOX_WIRE = 0

try:
    from guitest import check, finish, plugin_problem, report, require, run, section, shot, widgets_of

    _held = []

    def make(plugin_id, name, x, y):
        node = app.createNode(plugin_id)
        require(node is not None, "create " + plugin_id, plugin_problem(plugin_id))
        node.setScriptName(name)
        node.setPosition(x, y)
        return node

    cube = make("GeoPrimitive", "Cube", 0, 0)
    cube.getParam("type").setValue(CUBE)
    cube.getParam("cubeSubdivisions").set(SUBDIVISIONS, SUBDIVISIONS, SUBDIVISIONS)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    viewer.setPosition(0, 200)
    for name in ("polygonBudget", "polygonLimit", "budgetBoxes"):
        require(viewer.getParam(name) is not None, "the Viewer has a %s knob" % name)
    default_limit = viewer.getParam("polygonLimit").getValue()

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        if not views:
            return None
        v = views[0]
        _held.append(v)
        if not v.property("natronSceneRecordBudget") or not v.property("natronSceneRecordBoxes"):
            v.setProperty("natronSceneRecordBudget", True)
            v.setProperty("natronSceneRecordBoxes", True)
            v.update()
        return v

    def prop(name):
        v = view()
        return v.property(name) if v is not None else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def budget():
        value = prop("natronSceneBudget")
        return dict(value) if value else {}

    def paths(key):
        return sorted(str(p) for p in (budget().get(key) or []))

    def budget_boxes():
        """The budget boxes the last frame drew: (path, kind) each."""
        boxes = prop("natronSceneBoxes")
        return [(str(b[0]), str(b[1])) for b in (boxes or []) if str(b[1]).startswith("budgetBox")]

    def settle():
        v = view()
        if v is not None:
            v.update()
        return ("sleep", SETTLE_MS)

    def solved():
        b = budget()
        return (int(b.get("serial", 0)) > 0 and int(b.get("serial", 0)) >= int(b.get("requested", 0))
                and not b.get("idlePending", False))

    def resolve(label, edit):
        """Runs edit, then waits for the budget it brings to reach the screen."""
        before = int(budget().get("requested", 0))
        edit()
        ok = yield ("until", lambda: int(budget().get("requested", 0)) > before and solved(), POLL_TIMEOUT_S)
        check(ok, "%s: a new budget is solved and applied (%r)" % (label, dict((k, budget().get(k)) for k in
                                                                              ("serial", "requested", "idlePending"))))
        yield settle()

    def steps():
        require(viewer.connectInput(0, cube), "connect the Viewer to the Cube")
        ok = yield ("until", lambda: view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the scene view is up")
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "the view shows the cube (%r)" % (prop("natronSceneError"),))
        require(prop("natronSceneRenderer") == STORM_ID, "the view renders with Storm (%r)" % (prop("natronSceneRenderer"),))
        viewer.getParam("budgetBoxes").setValue(BOX_WIRE)

        section("the default limit leaves the cube whole")
        ok = yield ("until", lambda: solved() and int(budget().get("nativeUnits", 0)) >= 1, POLL_TIMEOUT_S)
        b = budget()
        check(ok, "the cube's partitions are native units (%r)" % (b.get("nativeUnits"),))
        check(b.get("on") is True and int(b.get("demoted", -1)) == 0,
              "nothing is demoted under the default limit (%r, %r)" % (b.get("on"), b.get("demoted")))
        check(budget_boxes() == [], "no budget box is drawn (%r)" % (budget_boxes()[:3],))
        yield settle()
        shot("m625-budget-default.png")

        section("a tiny limit boxes the cube")
        yield from resolve("Polygon Limit %d" % TINY_LIMIT, lambda: viewer.getParam("polygonLimit").setValue(TINY_LIMIT))
        ok = yield ("until", lambda: int(budget().get("demoted", 0)) >= 1 and budget_boxes() != [], POLL_TIMEOUT_S)
        b = budget()
        demoted = paths("demotedPaths")
        boxed = sorted(set(p for p, _ in budget_boxes()))
        report("NOTE native units %r, demoted %r, boxes %r" % (b.get("nativeUnits"), demoted, boxed))
        check(ok and int(b.get("demoted", 0)) == len(demoted) and len(demoted) >= 1,
              "the cube is demoted under a limit of %d (%r, %r)" % (TINY_LIMIT, b.get("demoted"), demoted))
        check(bool(demoted) and set(demoted) <= set(boxed),
              "every demoted unit is drawn as a budget box (demoted %r, boxed %r)" % (demoted, boxed))
        shot("m625-budget-boxed.png")

        section("the budget off draws the cube in full")
        viewer.getParam("polygonBudget").setValue(False)
        ok = yield ("until", lambda: int(budget().get("serial", -1)) == 0 and budget().get("on") is False, POLL_TIMEOUT_S)
        check(ok, "turning the budget off clears the applied budget (%r)" % (budget().get("serial"),))
        yield settle()
        b = budget()
        check(int(b.get("demoted", -1)) == 0 and int(b.get("hidden", -1)) == 0 and int(b.get("masked", -1)) == 0,
              "nothing is demoted or hidden (%r, %r, %r)" % (b.get("demoted"), b.get("hidden"), b.get("masked")))
        check(budget_boxes() == [], "no budget box is drawn (%r)" % (budget_boxes()[:3],))
        shot("m625-budget-off.png")

        viewer.getParam("polygonBudget").setValue(True)
        viewer.getParam("polygonLimit").setValue(default_limit)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
