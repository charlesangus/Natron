"""Every panel lets its pane shrink to 150x150 px, and the default layout keeps its panel sizes.

The script checks:
  - at the default layout the properties pane takes about 35% of the window width and the viewer and node graph
    panes half of their column each, as no 3D side bars show to grow the viewer pane; the properties bin, node
    graph and viewer each fill their pane below its header; the exact sizes are reported as NOTE lines
    (screenshot m871_panels_default);
  - no pane header shows tab scroll buttons at the default layout;
  - a Roto node's settings, opened in the properties bin, show the layer tree at least ROTO_TREE_HEIGHT px high and
    as tall as its preferred height;
  - for each of the properties bin, scene graph, geometry spreadsheet, curve editor, dope sheet, script editor,
    progress panel, asset gallery and a histogram: docked alone into a pane carved out of the viewer's pane and
    grown to GROWN_WIDTH x GROWN_HEIGHT, the panel fills the pane; set to TARGET x TARGET px through the pane's
    splitters, the pane is at most TARGET px high and at most TARGET px wide, the panel's minimum size fits TARGET x TARGET less the header,
    and the panel's geometry lies inside the pane (screenshot m871_<panel>_150);
  - the scene graph at SCENE_GRAPH_SIZE keeps its tree viewport visible with a positive height (screenshot
    m871_sceneGraph_250x300), and at TARGET px wide its tree still shows and a header bar shows its "»" button.

Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to $NATRON_GUI_TEST_OUT
(default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0
POLL_TIMEOUT_S = 30.0
SETTLE_MS = 800
TARGET = 150
GROWN_WIDTH = 500
GROWN_HEIGHT = 360
TOLERANCE = 2
ROTO_TREE_HEIGHT = 350
PROPERTIES_RATIO = (0.30, 0.40)
HALF_RATIO = (0.49, 0.51)
SCENE_GRAPH_SIZE = (250, 300)
SCENE_GRAPH_HEADER_BARS = ("sceneGraphSourceBar", "sceneGraphFilterBar")

PANELS = (
    ("properties", "#propertiesBinWrapper"),
    ("sceneGraph", "SceneGraphPanel"),
    ("geometrySpreadsheet", "GeoSpreadsheetPanel"),
    ("curveEditor", "CurveEditor"),
    ("dopeSheetEditor", "#dopeSheetEditor"),
    ("scriptEditor", "ScriptEditor"),
    ("progress", "ProgressPanel"),
    ("assetGallery", "AssetGalleryPanel"),
)

ROOT = os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd())

try:
    from PySide6.QtCore import QMetaObject, QPoint, Qt
    from PySide6.QtWidgets import QApplication, QSizePolicy, QSplitter, QToolButton, QTreeWidget, QWidget

    import NatronEngine
    from guitest import check, class_name, finish, plugin_problem, report, require, run, section, shot, widgets_of

    def splitter_of(widget, orientation):
        child = widget
        sp = widget.parentWidget()
        while sp is not None and not (isinstance(sp, QSplitter) and sp.orientation() == orientation):
            child = sp
            sp = sp.parentWidget()
        return sp, child

    def set_pane_size(pane, orientation, target):
        for _ in range(4):
            sp, child = splitter_of(pane, orientation)
            if sp is None:
                return False
            sizes = list(sp.sizes())
            i = sp.indexOf(child)
            delta = target - sizes[i]
            if delta == 0:
                break
            j = i + 1 if i + 1 < len(sizes) else i - 1
            sizes[i] += delta
            sizes[j] -= delta
            sp.setSizes(sizes)
            QApplication.processEvents()
        return True

    def set_pane(pane, width, height):
        return set_pane_size(pane, Qt.Vertical, height) and set_pane_size(pane, Qt.Horizontal, width)

    def ratio_in_splitter(pane, orientation):
        sp, child = splitter_of(pane, orientation)
        if sp is None:
            return None
        sizes = list(sp.sizes())
        total = sum(sizes)
        return float(sizes[sp.indexOf(child)]) / total if total > 0 else None

    def pane_widget(name):
        found = [p for p in widgets_of("TabWidget") if p.objectName() == name]
        return found[0] if found else None

    def pane_holding(widget):
        w = widget
        while w is not None:
            if class_name(w) == "TabWidget":
                return w
            w = w.parentWidget()
        return None

    def header_of(pane):
        found = [w for w in pane.findChildren(QWidget) if class_name(w) == "TabWidgetHeader"]
        return found[0] if found else None

    def widgets_matching(key):
        """Widgets of a class, or of the object name after "#" for classes without a meta-object of their own."""
        if key.startswith("#"):
            return [w for w in QApplication.allWidgets() if w.objectName() == key[1:]]
        return widgets_of(key)

    def panel_in(pane, cls):
        found = [w for w in widgets_matching(cls) if w.isVisible() and pane.isAncestorOf(w)]
        return found[0] if found else None

    def visible_one(cls):
        found = [w for w in widgets_matching(cls) if w.isVisible()]
        return found[0] if found else None

    def policy_bits(policy):
        return policy.value if hasattr(policy, "value") else int(policy)

    def smart_min(w):
        """The size a splitter can squeeze w to, after Qt's qSmartMinSize."""
        shrink = policy_bits(QSizePolicy.PolicyFlag.ShrinkFlag)
        ignore = policy_bits(QSizePolicy.PolicyFlag.IgnoreFlag)
        pol = w.sizePolicy()
        hint = w.sizeHint()
        msh = w.minimumSizeHint()
        explicit = w.minimumSize()

        def one(policy, h, m, e):
            bits = policy_bits(policy)
            if e > 0:
                return e
            if bits & ignore:
                return 0
            if bits & shrink:
                return max(m, 0)
            return max(h, m, 0)

        return (one(pol.horizontalPolicy(), hint.width(), msh.width(), explicit.width()),
                one(pol.verticalPolicy(), hint.height(), msh.height(), explicit.height()))

    def inside(panel, pane):
        origin = panel.mapTo(pane, QPoint(0, 0))
        return (origin.x() >= 0 and origin.y() >= 0
                and origin.x() + panel.width() <= pane.width() + TOLERANCE
                and origin.y() + panel.height() <= pane.height() + TOLERANCE)

    def fills(panel, pane):
        header = header_of(pane)
        header_h = header.height() if header is not None else 0
        return (panel.width() >= pane.width() - TOLERANCE
                and panel.height() >= pane.height() - header_h - TOLERANCE)

    def check_shrunk(label, pane, panel):
        header = header_of(pane)
        header_h = header.height() if header is not None else 0
        report("NOTE %s at %dx%d: pane %dx%d, panel %dx%d" % (label, TARGET, TARGET, pane.width(), pane.height(),
                                                             panel.width(), panel.height()))
        check(pane.height() <= TARGET + TOLERANCE, "%s: the pane is at most %d px high (%d)" % (label, TARGET, pane.height()))
        check(pane.width() <= TARGET + TOLERANCE, "%s: the pane is at most %d px wide (%d)" % (label, TARGET, pane.width()))
        min_w, min_h = smart_min(panel)
        check(min_w <= TARGET, "%s: the panel's minimum width fits %d px (%d)" % (label, TARGET, min_w))
        check(min_h <= TARGET - header_h,
              "%s: the panel's minimum height fits %d px under the header (%d)" % (label, TARGET - header_h, min_h))
        check(inside(panel, pane), "%s: the panel's geometry lies inside the pane" % label)

    def check_scene_graph_tree(label, panel):
        trees = [w for w in panel.findChildren(QWidget) if w.objectName() == "sceneGraphTree"]
        check(bool(trees), "%s: the scene graph has its tree" % label)
        if not trees:
            return
        viewport = trees[0].viewport()
        report("NOTE %s tree %dx%d, viewport %dx%d" % (label, trees[0].width(), trees[0].height(),
                                                       viewport.width(), viewport.height()))
        check(viewport.isVisible() and viewport.height() > 0,
              "%s: the tree viewport is visible with a positive height (%d)" % (label, viewport.height()))
        check(first_row_visible(trees[0]), "%s: the tree shows at least one row (%d rows)" % (label, row_count(trees[0])))

    def row_count(tree):
        model = tree.model()
        return model.rowCount() if model is not None else 0

    def first_row_visible(tree):
        if row_count(tree) == 0 or not tree.viewport().isVisible():
            return False
        rect = tree.visualRect(tree.model().index(0, 0))
        return rect.isValid() and rect.height() > 0 and tree.viewport().rect().intersects(rect)

    def scene_tree_has_rows():
        panel = panel_in(pane_widget(lower_name_box[0]), "SceneGraphPanel")
        if panel is None:
            return False
        trees = [w for w in panel.findChildren(QWidget) if w.objectName() == "sceneGraphTree"]
        return bool(trees) and row_count(trees[0]) > 0

    def header_overflow_shown(panel):
        shown = []
        for bar in panel.findChildren(QWidget):
            if bar.objectName() not in SCENE_GRAPH_HEADER_BARS:
                continue
            for button in bar.findChildren(QToolButton):
                if button.objectName() == "overflowButton" and button.parentWidget() is bar and button.isVisibleTo(bar):
                    shown.append(bar.objectName())
        return shown

    lower_name_box = [None]

    def scene_graph_squeezed(pane_name):
        width, height = SCENE_GRAPH_SIZE
        pane = pane_widget(pane_name)
        require(set_pane(pane, width, height), "the test pane sits in both splitters")
        yield ("sleep", SETTLE_MS)
        pane = pane_widget(pane_name)
        panel = panel_in(pane, "SceneGraphPanel")
        require(panel is not None, "the scene graph shows at %dx%d" % (width, height))
        label = "sceneGraph at %dx%d" % (width, height)
        lower_name_box[0] = pane_name
        scene = app.createNode("USDRead")
        require(scene is not None, "create a USDRead", plugin_problem("USDRead"))
        scene.getParam("initialDraw").setValue(3)
        scene.getParam("filename").setValue(os.path.join(ROOT, "Tests", "fixtures", "sceneKindPayloads", "world.usda"))
        require(app.getNode("Viewer1").connectInput(0, scene), "connect the Viewer to the USDRead")
        ok = yield ("until", scene_tree_has_rows, STARTUP_TIMEOUT_S)
        require(ok, "the scene graph tree lists rows")
        yield ("sleep", SETTLE_MS)
        pane = pane_widget(pane_name)
        panel = panel_in(pane, "SceneGraphPanel")
        report("NOTE %s: pane %dx%d, panel %dx%d" % (label, pane.width(), pane.height(), panel.width(), panel.height()))
        check(inside(panel, pane), "%s: the panel's geometry lies inside the pane" % label)
        check_scene_graph_tree(label, panel)
        shot("m871_sceneGraph_%dx%d.png" % (width, height))

        require(set_pane(pane, TARGET, height), "the test pane sits in both splitters")
        yield ("sleep", SETTLE_MS)
        pane = pane_widget(pane_name)
        panel = panel_in(pane, "SceneGraphPanel")
        require(panel is not None, "the scene graph shows at %d px wide" % TARGET)
        label = "sceneGraph at %dx%d" % (TARGET, height)
        report("NOTE %s: pane %dx%d, panel %dx%d" % (label, pane.width(), pane.height(), panel.width(), panel.height()))
        check(smart_min(panel)[0] <= TARGET, "%s: the panel's minimum width fits (%d)" % (label, smart_min(panel)[0]))
        check(inside(panel, pane), "%s: the panel's geometry lies inside the pane" % label)
        check_scene_graph_tree(label, panel)
        shown = header_overflow_shown(panel)
        check(bool(shown), "%s: a header bar shows its \u00bb button (%s)" % (label, ", ".join(shown) or "none"))
        shot("m871_sceneGraph_%dw.png" % TARGET)

    def steps():
        if app.getNode("Viewer1") is None:
            require(app.createNode("Viewer") is not None, "create a Viewer")
        ok = yield ("until", lambda: visible_one("ViewerTab") is not None and visible_one("#propertiesBinWrapper") is not None,
                    STARTUP_TIMEOUT_S)
        require(ok, "the viewer and the properties bin are up")
        yield ("sleep", SETTLE_MS)

        section("default layout")
        for pane in widgets_of("TabWidget"):
            header = header_of(pane)
            if header is None or not header.isVisible():
                continue
            shown = [b for b in header.findChildren(QToolButton) if b.isVisible() and b.parentWidget() is not None
                     and class_name(b.parentWidget()) == "TabBar"]
            check(not shown, "the header of pane %s shows no tab scroll buttons" % pane.objectName())
        window = QApplication.activeWindow() or visible_one("ViewerTab").window()
        report("NOTE window %dx%d" % (window.width(), window.height()))
        props = visible_one("#propertiesBinWrapper")
        graph = visible_one("NodeGraph")
        viewer = visible_one("ViewerTab")
        require(props is not None and graph is not None and viewer is not None,
                "the properties bin, node graph and viewer show")
        props_pane = pane_holding(props)
        graph_pane = pane_holding(graph)
        viewer_pane = pane_holding(viewer)
        require(props_pane is not None and graph_pane is not None and viewer_pane is not None,
                "each sits in a pane")
        r = ratio_in_splitter(props_pane, Qt.Horizontal)
        report("NOTE default properties pane %dx%d, ratio %s" % (props_pane.width(), props_pane.height(), r))
        check(r is not None and PROPERTIES_RATIO[0] <= r <= PROPERTIES_RATIO[1],
              "the properties pane takes %.2f-%.2f of the width (%s)" % (PROPERTIES_RATIO[0], PROPERTIES_RATIO[1], r))
        for label, pane in (("viewer", viewer_pane), ("node graph", graph_pane)):
            r = ratio_in_splitter(pane, Qt.Vertical)
            report("NOTE default %s pane %dx%d, ratio %s" % (label, pane.width(), pane.height(), r))
            check(r is not None and HALF_RATIO[0] <= r <= HALF_RATIO[1],
                  "the %s pane takes %.2f-%.2f of its column (%s)" % (label, HALF_RATIO[0], HALF_RATIO[1], r))
        for label, panel, pane in (("properties bin", props, props_pane), ("node graph", graph, graph_pane),
                                   ("viewer", viewer, viewer_pane)):
            report("NOTE default %s %dx%d (sizeHint %dx%d)" % (label, panel.width(), panel.height(),
                                                              panel.sizeHint().width(), panel.sizeHint().height()))
            check(fills(panel, pane), "the %s fills its pane below the header" % label)
        shot("m871_panels_default.png")

        section("roto tree keeps its height")
        opened = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        roto = app.createNode("Roto", -1, None, opened)
        require(roto is not None, "create Roto", plugin_problem("Roto"))
        ok = yield ("until", lambda: visible_one("RotoPanel") is not None, POLL_TIMEOUT_S)
        require(ok, "the Roto settings panel shows")
        yield ("sleep", SETTLE_MS)
        roto_panel = visible_one("RotoPanel")
        trees = [t for t in roto_panel.findChildren(QTreeWidget) if t.isVisible()]
        require(trees, "the Roto panel shows its layer tree")
        tree = trees[0]
        report("NOTE roto tree %dx%d, sizeHint %dx%d" % (tree.width(), tree.height(),
                                                         tree.sizeHint().width(), tree.sizeHint().height()))
        check(tree.sizeHint().height() >= ROTO_TREE_HEIGHT,
              "the Roto tree prefers at least %d px of height (%d)" % (ROTO_TREE_HEIGHT, tree.sizeHint().height()))
        check(tree.height() >= tree.sizeHint().height() - TOLERANCE,
              "the Roto tree is as tall as it prefers (%d of %d)" % (tree.height(), tree.sizeHint().height()))
        check(smart_min(tree)[1] < ROTO_TREE_HEIGHT,
              "the Roto tree no longer has a %d px minimum height (%d)" % (ROTO_TREE_HEIGHT, smart_min(tree)[1]))
        roto_panel = None
        trees = None
        tree = None
        require(roto.destroy() is not False, "delete the Roto node")
        yield ("sleep", SETTLE_MS)

        section("test pane")
        home = app.getTabWidget(viewer_pane.objectName())
        require(home is not None, "the viewer's pane has a Python handle")
        upper = home.splitHorizontally()
        require(upper is not None, "split the viewer's pane")
        lower = upper.splitVertically()
        require(lower is not None, "split the new pane")
        lower_name = lower.getScriptName()
        parking = app.getTabWidget(graph_pane.objectName())
        require(parking is not None, "the node graph's pane has a Python handle")
        yield ("sleep", SETTLE_MS)

        for script_name, cls in PANELS:
            section(script_name)
            require(app.moveTab(script_name, lower), "move %s into the test pane" % script_name)
            lower.setCurrentIndex(lower.count() - 1)
            yield ("sleep", SETTLE_MS)
            pane = pane_widget(lower_name)
            require(pane is not None, "the test pane exists")
            require(set_pane(pane, GROWN_WIDTH, GROWN_HEIGHT), "the test pane sits in both splitters")
            yield ("sleep", SETTLE_MS)
            pane = pane_widget(lower_name)
            panel = panel_in(pane, cls)
            require(panel is not None, "%s shows in the test pane" % script_name)
            report("NOTE %s grown: pane %dx%d, panel %dx%d" % (script_name, pane.width(), pane.height(),
                                                               panel.width(), panel.height()))
            check(fills(panel, pane), "%s fills the grown pane below the header" % script_name)
            panel = None
            if script_name == "sceneGraph":
                yield from scene_graph_squeezed(lower_name)
            require(set_pane(pane, TARGET, TARGET), "the test pane sits in both splitters")
            yield ("sleep", SETTLE_MS)
            pane = pane_widget(lower_name)
            panel = panel_in(pane, cls)
            require(panel is not None, "%s still shows in the shrunk pane" % script_name)
            check_shrunk(script_name, pane, panel)
            shot("m871_%s_150.png" % script_name)
            panel = None
            pane = None
            require(app.moveTab(script_name, parking), "move %s out of the test pane" % script_name)
            yield ("sleep", SETTLE_MS)

        section("histogram")
        pane = pane_widget(lower_name)
        require(pane is not None, "the test pane exists")
        QMetaObject.invokeMethod(pane, "newHistogramHere")
        ok = yield ("until", lambda: panel_in(pane_widget(lower_name), "Histogram") is not None, POLL_TIMEOUT_S)
        require(ok, "a histogram opens in the test pane")
        pane = pane_widget(lower_name)
        require(set_pane(pane, TARGET, TARGET), "the test pane sits in both splitters")
        yield ("sleep", SETTLE_MS)
        pane = pane_widget(lower_name)
        panel = panel_in(pane, "Histogram")
        require(panel is not None, "the histogram still shows in the shrunk pane")
        check_shrunk("histogram", pane, panel)
        shot("m871_histogram_150.png")
        finish()

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
