"""USDExtractInstances and USDPrune on the instances of a point instancer, checked on the 3D viewer
and the Scene Graph panel.

Graph: USDRead of Tests/fixtures/point-instancer-six.usda (/World/inst, six cubes in a row, each its
own displayColor: 0 red, 1 green, 2 blue, 3 yellow, 4 magenta, 5 cyan) into USDExtractInstances
(Instances /World/inst[0 2]) into USDPrune (/World/inst[4], Hide) into Viewer1. Guides and the grid
are hidden and the view draws unshaded, so a cube's colour on screen says whether it is drawn.

The view is first read with the USDRead alone, which gives every cube's place and size. Then, with
the two nodes in, it must draw cubes 0, 1, 2, 3 and 5 where they were, in their colours, and nothing
magenta. Pruning /extracted as well must leave only cubes 1, 3 and 5, which shows that the
instancer's mask hides 0, 2 and 4 and that the red and blue cubes come from the extracted prims.
The script then checks:
  - the Scene Graph panel lists /extracted/inst/instance_0 and instance_2, and nothing else there;
  - editing Prim Path moves them, to /moved, leaving no /extracted in the panel, with the
    view unchanged;
  - Type Native Instances disables Flatten Hierarchy, Deactivate Extracted Instancers and
    Scalar Primvars; Prototype From Existing Primitives enables
    Prototype Prim and Modify Source; Freeze Extraction enables Frame;
  - an Instances entry on a prim that is not a point instancer shows the node's error, and
    restoring the entry clears it and draws the cubes again.

Screenshots for sign-off: usd-extract-instances-viewer.png (the viewer) and
usd-extract-instances-panel.png (the USDExtractInstances settings panel).

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 700
READ_INTERVAL_MS = 200
HUD_MARGIN = 28
# Fewer pixels of a colour than this are noise: antialiasing, the HUD.
MIN_PIXELS = 40
# How far a cube's centre may sit from where the USDRead alone drew it, in view pixels.
CENTRE_TOLERANCE = 10
SIZE_RATIO = (0.7, 1.3)
NUKE_PRESET = 0
MODE_HIDE = 1
TYPE_NATIVE = 1
TYPE_POINT = 0
PROTOTYPE_EXISTING = 1
PROTOTYPE_INSTANCES = 0

INSTANCES = "/World/inst[0 2]"
PRUNE_PATTERN = "/World/inst[4]"
NOT_AN_INSTANCER = "/World/Marker[1]"
EXTRACTED = "/extracted"
MOVED = "/moved"
COLOURS = ["red", "green", "blue", "yellow", "magenta", "cyan"]
# Channel on/off pattern of each colour; the fixture's displayColor uses 0.9 and 0.05.
PATTERNS = {
    (1, 0, 0): "red", (0, 1, 0): "green", (0, 0, 1): "blue",
    (1, 1, 0): "yellow", (1, 0, 1): "magenta", (0, 1, 1): "cyan",
}
CHAIN = ["red", "green", "blue", "yellow", "cyan"]
MASK_ONLY = ["green", "yellow", "cyan"]
ALWAYS_ENABLED = ["type", "instances", "primPath", "primName", "prototype", "makeInstanceable", "bindMaterials",
                  "sourceMode", "freezeExtraction"]
POINT_ONLY = ["flattenHierarchy", "deactivateExtractedInstancers", "scalarPrimvars"]
EXISTING_ONLY = ["prototypePrim", "modifySource"]

try:
    import NatronEngine
    from PySide6.QtCore import QModelIndex, Qt
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QApplication, QLabel, QLineEdit, QTreeView

    from guitest import (FIXTURES, OUT, check, class_name, fetch_rows, finish, node_error, plugin_problem, report,
                         require, run, section, viewer_up, widgets_of)

    PATH_ROLE = Qt.UserRole + 1

    navigation = NatronEngine.natron.getSettings().getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    original_navigation = navigation.getValue()
    navigation.setValue(NUKE_PRESET)

    fixture = os.path.join(FIXTURES, "point-instancer-six.usda")
    require(os.path.isfile(fixture), "fixture exists: " + fixture)

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(fixture)
    props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
    extract = app.createNode("USDExtractInstances", -1, None, props)
    require(extract is not None, "create USDExtractInstances", plugin_problem("USDExtractInstances"))
    prune = app.createNode("USDPrune")
    require(prune is not None, "create USDPrune", plugin_problem("USDPrune"))
    knobs = {}
    for name in ALWAYS_ENABLED + POINT_ONLY + EXISTING_ONLY + ["frame"]:
        knobs[name] = extract.getParam(name)
        require(knobs[name] is not None, "USDExtractInstances has a %s parameter" % name)
    pattern = prune.getParam("primPattern")
    mode = prune.getParam("mode")
    require(pattern is not None, "USDPrune has a primPattern parameter")
    require(mode is not None, "USDPrune has a mode parameter")
    knobs["instances"].setValue(INSTANCES)
    pattern.setValue(PRUNE_PATTERN)
    mode.setValue(MODE_HIDE)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    extract.setPosition(0, 100)
    prune.setPosition(0, 200)
    viewer.setPosition(0, 300)

    CTRL, SHIFT = Qt.ControlModifier, Qt.ShiftModifier

    _held = []
    baseline = {}
    latest = {}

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

    def key(v, k, modifiers=Qt.NoModifier):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def extract_panel():
        label = extract.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            if not panel.isVisible():
                continue
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
            if label in (panel.windowTitle() or ""):
                return hold(panel)
        return None

    def graph_tree():
        panels = widgets_of("SceneGraphPanel")
        if not panels:
            return None
        try:
            return hold(hold(panels[0]).findChild(QTreeView, "sceneGraphTree"))
        except RuntimeError:
            return None

    def rows(parent=QModelIndex()):
        t = graph_tree()
        try:
            m = hold(t.model()) if t is not None else None
            if m is None:
                return []
            fetch_rows(m, parent)
            return [m.index(r, 0, parent) for r in range(m.rowCount(parent))]
        except RuntimeError:
            return []

    def path_of(index):
        return str(index.data(PATH_ROLE))

    def find(path):
        parent = QModelIndex()
        found = QModelIndex()
        parts = path.strip("/").split("/")
        for depth in range(1, len(parts) + 1):
            prefix = "/" + "/".join(parts[:depth])
            found = QModelIndex()
            for index in rows(parent):
                if path_of(index) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def children_of(path):
        index = find(path)
        if not index.isValid():
            return None
        return sorted(path_of(i).rsplit("/", 1)[1] for i in rows(index))

    def extracted_under(root):
        return children_of(root + "/inst") == ["instance_0", "instance_2"]

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def classify(c):
        bits = tuple(1 if v > 150 else 0 if v < 110 else None for v in (c.red(), c.green(), c.blue()))
        return PATTERNS.get(bits)

    def measure(image, step=3):
        """Per colour, the number of sampled pixels and their mean position."""
        sums = dict((n, [0, 0, 0]) for n in COLOURS)
        if image is not None:
            for y in range(HUD_MARGIN, image.height() - HUD_MARGIN, step):
                for x in range(0, image.width(), step):
                    name = classify(image.pixelColor(x, y))
                    if name is not None:
                        s = sums[name]
                        s[0] += 1
                        s[1] += x
                        s[2] += y
        return dict((n, (s[0], s[1] / float(s[0]), s[2] / float(s[0])) if s[0] else (0, 0.0, 0.0)) for n, s in sums.items())

    def drawn_of(stats):
        return [n for n in COLOURS if stats[n][0] >= MIN_PIXELS]

    def summary(stats):
        return dict((n, stats[n][0]) for n in COLOURS)

    def wait_drawn(expected, what):
        """Steps that read the view until it draws exactly expected on two reads in a row, or time
        out; the view is never asked to repaint."""
        deadline = time.time() + POLL_TIMEOUT_S
        stats = None
        matched = 0
        while True:
            yield ("sleep", READ_INTERVAL_MS)
            if scene_drawn():
                stats = measure(crop())
                matched = matched + 1 if drawn_of(stats) == [n for n in COLOURS if n in expected] else 0
                if matched >= 2:
                    break
            if time.time() > deadline:
                break
        latest.clear()
        if stats:
            latest.update(stats)
        v = view()
        error = v.property("natronSceneError") if v is not None else None
        check(matched >= 2, "%s: the view draws %s (pixels %r; error %r)"
              % (what, ", ".join(expected) or "nothing", summary(stats) if stats else None, error))

    def check_against_baseline(names, what):
        wrong = []
        for n in names:
            count, cx, cy = latest.get(n, (0, 0.0, 0.0))
            bcount, bx, by = baseline[n]
            if abs(cx - bx) > CENTRE_TOLERANCE or abs(cy - by) > CENTRE_TOLERANCE:
                wrong.append("%s centre (%.0f, %.0f) against (%.0f, %.0f)" % (n, cx, cy, bx, by))
            if not (SIZE_RATIO[0] * bcount <= count <= SIZE_RATIO[1] * bcount):
                wrong.append("%s %d pixels against %d" % (n, count, bcount))
        check(not wrong, "%s: %s sit where and as large as the USDRead alone drew them (%s)"
              % (what, ", ".join(names), "; ".join(wrong)))

    def check_no_errors(what):
        check(node_error(extract) == "", "%s: USDExtractInstances shows no error or warning (%r)"
              % (what, node_error(extract)))
        check(node_error(prune) == "", "%s: USDPrune shows no error or warning (%r)" % (what, node_error(prune)))

    def check_enabled(name, expected, what):
        actual = bool(knobs[name].getIsEnabled(0))
        check(actual == expected, "%s: %s is %s (is %s)" % (what, name, "enabled" if expected else "disabled",
                                                              "enabled" if actual else "disabled"))

    def check_states(point, existing, frozen, what):
        for name in ALWAYS_ENABLED:
            check_enabled(name, True, what)
        for name in POINT_ONLY:
            check_enabled(name, point, what)
        for name in EXISTING_ONLY:
            check_enabled(name, existing, what)
        check_enabled("frame", frozen, what)

    def wait_tree(predicate, what):
        ok = yield ("until", predicate, POLL_TIMEOUT_S)
        check(ok, what)

    def save_widget(widget, name):
        path = os.path.join(OUT, name)
        if widget.grab().save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        ok = yield ("until", lambda: extract_panel() is not None, POLL_TIMEOUT_S)
        require(ok, "the USDExtractInstances settings panel is open")
        home = ancestor_of_class(v, "TabWidget")
        require(home is not None, "the scene view is in a pane")
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: graph_tree() is not None and graph_tree().isVisible() and find("/World/inst").isValid(),
                    POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel lists /World/inst")
        v = view()
        report("NOTE scene view %dx%d" % (v.width(), v.height()))
        key(v, Qt.Key_G, CTRL | SHIFT)
        key(v, Qt.Key_G, CTRL)
        key(v, Qt.Key_6, CTRL)
        key(v, Qt.Key_A)
        yield ("sleep", SETTLE_MS)
        require(v.property("natronSceneShowGuides") is False, "Ctrl+Shift+G hides the guides")
        require(v.property("natronSceneShowGrid") is False, "Ctrl+G hides the grid")
        require(v.property("natronSceneDrawMode") == "unshaded",
                "Ctrl+6 draws unshaded (%r)" % v.property("natronSceneDrawMode"))

        section("USDRead alone")
        yield from wait_drawn(COLOURS, "the USDRead alone")
        baseline.update(latest)
        check(all(baseline[n][0] >= MIN_PIXELS for n in COLOURS), "every cube was measured (%r)" % summary(baseline))
        xs = [baseline[n][1] for n in COLOURS]
        check(xs == sorted(xs), "the cubes run left to right in instance order (centres %r)" % [round(x) for x in xs])
        check(children_of("/World") == ["Marker", "inst"], "the panel lists /World/inst and /World/Marker (%r)"
              % (children_of("/World"),))
        check(not find(EXTRACTED).isValid(), "the panel has no %s yet" % EXTRACTED)

        section("extract and prune")
        require(extract.connectInput(0, usd), "connect the USDExtractInstances to the USDRead")
        require(prune.connectInput(0, extract), "connect the USDPrune to the USDExtractInstances")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, prune), "connect the Viewer to the USDPrune")
        yield from wait_drawn(CHAIN, "extract %s, prune %s" % (INSTANCES, PRUNE_PATTERN))
        check_against_baseline(CHAIN, "extract and prune")
        check(latest["magenta"][0] < MIN_PIXELS, "nothing is drawn where instance 4 was (%d magenta pixels)" % latest["magenta"][0])
        check_no_errors("extract and prune")
        yield from wait_tree(lambda: extracted_under(EXTRACTED), "the panel lists %s/inst/instance_0 and instance_2 only (%r)"
                             % (EXTRACTED, children_of(EXTRACTED + "/inst")))
        check(children_of(EXTRACTED) == ["inst"], "%s holds only inst (%r)" % (EXTRACTED, children_of(EXTRACTED)))
        check(find("/World/inst").isValid(), "the instancer is still at /World/inst")

        section("instancer mask")
        pattern.setValue(EXTRACTED + " " + PRUNE_PATTERN)
        yield from wait_drawn(MASK_ONLY, "with %s pruned too" % EXTRACTED)
        check_against_baseline(MASK_ONLY, "instancer mask")
        check(latest["red"][0] < MIN_PIXELS and latest["blue"][0] < MIN_PIXELS and latest["magenta"][0] < MIN_PIXELS,
              "the instancer's mask hides instances 0, 2 and 4 (red, blue, magenta pixels %d, %d, %d)"
              % (latest["red"][0], latest["blue"][0], latest["magenta"][0]))
        pattern.setValue(PRUNE_PATTERN)
        yield from wait_drawn(CHAIN, "%s pruned no more" % EXTRACTED)

        section("primitive path")
        knobs["primPath"].setValue(MOVED)
        yield from wait_tree(lambda: extracted_under(MOVED) and not find(EXTRACTED).isValid(),
                             "the panel lists %s/inst/instance_0 and instance_2 and no %s" % (MOVED, EXTRACTED))
        check(children_of(MOVED) == ["inst"], "%s holds only inst (%r)" % (MOVED, children_of(MOVED)))
        yield from wait_drawn(CHAIN, "extracted under %s" % MOVED)
        check_against_baseline(CHAIN, "primitive path")
        check_no_errors("primitive path")
        knobs["primPath"].setValue(EXTRACTED)
        yield from wait_tree(lambda: extracted_under(EXTRACTED) and not find(MOVED).isValid(),
                             "the panel lists the extracted prims under %s again and no %s" % (EXTRACTED, MOVED))

        section("enabled knobs")
        check_states(True, False, False, "defaults")
        knobs["type"].setValue(TYPE_NATIVE)
        check_states(False, False, False, "Type Native Instances")
        knobs["type"].setValue(TYPE_POINT)
        check_states(True, False, False, "Type Point Instancer")
        knobs["prototype"].setValue(PROTOTYPE_EXISTING)
        check_states(True, True, False, "Prototype From Existing Primitives")
        knobs["prototype"].setValue(PROTOTYPE_INSTANCES)
        check_states(True, False, False, "Prototype From Instances")
        knobs["freezeExtraction"].setValue(True)
        check_states(True, False, True, "Freeze Extraction on")
        knobs["freezeExtraction"].setValue(False)
        check_states(True, False, False, "Freeze Extraction off")
        yield from wait_drawn(CHAIN, "knobs back at their defaults")
        check_against_baseline(CHAIN, "knobs back at their defaults")

        section("bad entry")
        knobs["instances"].setValue(NOT_AN_INSTANCER)
        ok = yield ("until", lambda: "point instancer" in node_error(extract).lower(), POLL_TIMEOUT_S)
        check(ok, "%s shows the node's error (%r)" % (NOT_AN_INSTANCER, node_error(extract)))
        knobs["instances"].setValue(INSTANCES)
        ok = yield ("until", lambda: node_error(extract) == "", POLL_TIMEOUT_S)
        check(ok, "restoring %s clears the error (%r)" % (INSTANCES, node_error(extract)))
        yield from wait_drawn(CHAIN, "entry restored")
        check_against_baseline(CHAIN, "entry restored")
        check_no_errors("entry restored")
        yield from wait_tree(lambda: extracted_under(EXTRACTED), "the panel lists the extracted prims again")

        section("screenshots")
        image = crop()
        path = os.path.join(OUT, "usd-extract-instances-viewer.png")
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)
        panel = extract_panel()
        check(panel is not None, "the USDExtractInstances settings panel is still open")
        if panel is not None:
            save_widget(panel, "usd-extract-instances-panel.png")

        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
