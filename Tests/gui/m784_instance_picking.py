"""Picking single instances of a point instancer in the 3D viewer, writing them into a USDPrune's
Prim Pattern, and the Scene Graph panel's Instances rows.

Graph: USDRead of a generated scene (/World/inst, a point instancer of nine red unit cubes on a 3x3
grid in the z = 0 plane, instance row * 3 + column, row 0 at the top) into Viewer1; later a USDPrune
between them, its settings open. Guides and the grid are hidden and the view draws unshaded, so a
cube's red on screen says whether it is drawn.

Checks:
  - the scene tool bar has the Prims and Instances buttons, Prims checked at first;
  - in Prims a click on a cube selects /World/inst, in Instances it selects /World/inst<i>, with
    no settings panel open, so no parameter is written;
  - with no settings panel open, a click on instance 3 and a Shift+click on instance 7 draw those
    two in the selection colour, unlike the other instances;
  - with the USDPrune's settings open, a click on instance 3 and a Shift+click on instance 7 set
    its Prim Pattern to /World/inst<3 7> in one undo step each, the panel's field shows it, and the
    view stops drawing them; a click on empty space leaves the Prim Pattern as it is; Undo takes it
    back to /World/inst<3>, then to empty;
  - the Scene Graph lists an Instances group under /World/inst with rows "[i] cube", and the rows of
    the selected instances are selected; selecting the row of instance 5 selects /World/inst<5> in
    the viewer, which draws it in the selection colour.

Mouse and key events are sent to the SceneViewport (synthesized window-system events do not reach
Natron's widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go
to $NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
"""
import os
import sys
import traceback

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

POLL_TIMEOUT_S = 30.0
STARTUP_TIMEOUT_S = 60.0
SETTLE_MS = 600
GRID_COLUMNS = 32
GRID_ROWS = 20
VIEWER_NAVIGATION_PRESET = 0
LEVEL_PRIMS = 0
LEVEL_INSTANCES = 1
MODE_HIDE = 1
INSTANCER = "/World/inst"
PICKED = [3, 7]
PATTERN = "/World/inst<3 7>"
SAMPLE_RADIUS = 3
HIGHLIGHT_DIFFERENCE = 60
UNSELECTED = 4
ROW_PICKED = 5

try:
    import NatronEngine
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt
    from PySide6.QtCore import QEvent, QItemSelectionModel, QModelIndex, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit, QMainWindow, QTreeView

    from guitest import (OUT, check, class_name, fetch_rows, finish, menu_of, node_error, plugin_problem, report, require,
                         run, section, shot, viewer_up, widgets_of)

    PATH_ROLE = Qt.UserRole + 1
    CTRL, SHIFT = Qt.ControlModifier, Qt.ShiftModifier

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    level = settings.getParam("viewer3DSelectionLevel")
    require(level is not None, "Preferences have a viewer3DSelectionLevel parameter")
    original_navigation = navigation.getValue()
    original_level = level.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)
    level.setValue(LEVEL_PRIMS)

    fixture_dir = os.path.realpath(os.path.join(OUT, "m784_instance_picking"))
    os.makedirs(fixture_dir, exist_ok=True)
    scene_path = os.path.join(fixture_dir, "instance_grid.usda")
    stage = Usd.Stage.CreateNew(scene_path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.Xform.Define(stage, "/World")
    instancer = UsdGeom.PointInstancer.Define(stage, INSTANCER)
    cube = UsdGeom.Cube.Define(stage, INSTANCER + "/Protos/cube")
    cube.CreateSizeAttr(1.0)
    cube.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.9, 0.05, 0.05)]))
    instancer.CreatePrototypesRel().SetTargets([Sdf.Path(INSTANCER + "/Protos/cube")])
    instancer.CreateProtoIndicesAttr(Vt.IntArray([0] * 9))
    instancer.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f(2.5 * (i % 3 - 1), 2.5 * (1 - i // 3), 0.0) for i in range(9)]))
    stage.GetRootLayer().Save()
    stage = None

    usd = app.createNode("USDRead")
    require(usd is not None, "create USDRead", plugin_problem("USDRead"))
    usd.getParam("initialDraw").setValue(3)
    usd.getParam("filename").setValue(scene_path)
    viewer = app.getNode("Viewer1")
    if viewer is None:
        viewer = app.createNode("Viewer")
    require(viewer is not None, "a Viewer exists")
    usd.setPosition(0, 0)
    viewer.setPosition(0, 300)

    _held = []
    nodes = {}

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

    def free_camera():
        v = view()
        value = v.property("natronSceneFreeCamera") if v is not None else None
        return [float(x) for x in value] if value else None

    def tool_bar():
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "sceneToolBar" and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def level_button(name):
        bar = tool_bar()
        return hold(bar.findChild(QAbstractButton, name)) if bar is not None else None

    def selection():
        v = view()
        value = v.property("natronSceneSelection") if v is not None else None
        return sorted(str(p) for p in value) if value else []

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def deferred_clicks(v):
        return int(v.property("natronSceneDeferredClicks") or 0)

    def click(v, pos, modifiers=Qt.NoModifier):
        """Clicks pos and returns the selection once the click is picked. A click the stage could
        not pick at once (stage busy, or a draw still filling) waits in natronSceneDeferredClicks
        and selects later, so reading the selection straight away returns an earlier click's."""
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        if deferred_clicks(v):
            ok = yield ("until", lambda: deferred_clicks(v) == 0, POLL_TIMEOUT_S)
            require(ok, "the click at (%d, %d) is picked within %ds (%d click(s) still waiting)"
                    % (pos.x(), pos.y(), POLL_TIMEOUT_S, deferred_clicks(v)))
        return selection()

    def key(v, k, modifiers=Qt.NoModifier):
        v.activateWindow()
        v.setFocus()
        QApplication.processEvents()
        QTest.keyClick(v, k, modifiers)
        QApplication.processEvents()

    def crop():
        v = view()
        if v is None:
            return None
        QApplication.processEvents()
        top_left = v.mapToGlobal(v.rect().topLeft())
        image = QGuiApplication.primaryScreen().grabWindow(0).toImage()
        return image.copy(top_left.x(), top_left.y(), v.width(), v.height())

    def red_at(image, p):
        """Whether most pixels around p are the cubes' red."""
        if image is None:
            return False
        red = 0
        total = 0
        for dy in range(-SAMPLE_RADIUS, SAMPLE_RADIUS + 1):
            for dx in range(-SAMPLE_RADIUS, SAMPLE_RADIUS + 1):
                x, y = p.x() + dx, p.y() + dy
                if 0 <= x < image.width() and 0 <= y < image.height():
                    c = image.pixelColor(x, y)
                    total += 1
                    if c.red() > 150 and c.green() < 110 and c.blue() < 110:
                        red += 1
        return total > 0 and red * 2 > total

    def mean_colour(image, p):
        """The mean (r, g, b) of the pixels around p."""
        if image is None:
            return None
        sums = [0, 0, 0]
        total = 0
        for dy in range(-SAMPLE_RADIUS, SAMPLE_RADIUS + 1):
            for dx in range(-SAMPLE_RADIUS, SAMPLE_RADIUS + 1):
                x, y = p.x() + dx, p.y() + dy
                if 0 <= x < image.width() and 0 <= y < image.height():
                    c = image.pixelColor(x, y)
                    sums[0] += c.red()
                    sums[1] += c.green()
                    sums[2] += c.blue()
                    total += 1
        return tuple(int(v / total) for v in sums) if total else None

    def colour_difference(a, b):
        return sum(abs(x - y) for x, y in zip(a, b)) if a is not None and b is not None else 0

    def panel_of(node):
        label = node.getLabel()
        for panel in widgets_of("NodeSettingsPanel"):
            for w in panel.findChildren(QLineEdit) + panel.findChildren(QLabel):
                try:
                    if w.text() == label:
                        return hold(panel)
                except RuntimeError:
                    continue
        return None

    def knob_field_text(node, script_name):
        """The text of the visible line edit of the knob script_name in node's settings panel,
        found by the knob's script name in bold in its tooltip."""
        panel = panel_of(node)
        if panel is None:
            return None
        tag = "<b>%s</b>" % script_name
        edits = panel.findChildren(QLineEdit)
        for w in edits:
            try:
                if w.isVisible() and tag in (w.toolTip() or ""):
                    return w.text()
            except RuntimeError:
                continue
        return None

    def edit_menu_action(prefix):
        for w in QApplication.topLevelWidgets():
            if isinstance(w, QMainWindow) and class_name(w) == "Gui" and w.menuBar() is not None:
                for act in w.menuBar().actions():
                    menu = menu_of(act)
                    if menu is not None and act.text().lower().startswith("edit"):
                        for a in menu.actions():
                            if a.text().lower().startswith(prefix):
                                return a
        return None

    def undo():
        a = edit_menu_action("undo")
        if not check(a is not None and a.isEnabled(), "an enabled Undo action is in the Edit menu"):
            return False
        a.trigger()
        QApplication.processEvents()
        return True

    def nearest(points, target):
        return min(points, key=lambda p: (p - target).manhattanLength())

    def centre_of(points):
        x = sum(p.x() for p in points) / float(len(points))
        y = sum(p.y() for p in points) / float(len(points))
        return nearest(points, QPoint(int(x), int(y)))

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

    def find(path):
        parent = QModelIndex()
        found = QModelIndex()
        parts = path.strip("/").split("/")
        for depth in range(1, len(parts) + 1):
            prefix = "/" + "/".join(parts[:depth])
            found = QModelIndex()
            for index in rows(parent):
                if str(index.data(PATH_ROLE)) == prefix:
                    found = index
                    break
            if not found.isValid():
                return found
            parent = found
        return found

    def instances_group():
        inst = find(INSTANCER)
        if not inst.isValid():
            return QModelIndex()
        for index in rows(inst):
            if not index.data(PATH_ROLE) and str(index.data(Qt.DisplayRole)) == "Instances":
                return index
        return QModelIndex()

    def instance_labels():
        group = instances_group()
        return [str(i.data(Qt.DisplayRole)) for i in rows(group)] if group.isValid() else []

    def selected_tree_paths():
        t = graph_tree()
        if t is None:
            return []
        try:
            return sorted(str(i.data(PATH_ROLE)) for i in t.selectionModel().selectedRows(0) if i.data(PATH_ROLE))
        except RuntimeError:
            return []

    def ancestor_of_class(widget, name):
        w = widget
        while w is not None:
            if class_name(w) == name:
                return w
            w = w.parentWidget()
        return None

    def save_widget(widget, name):
        path = os.path.join(OUT, name)
        if widget is not None and widget.grab().save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

    def save_view(name):
        image = crop()
        path = os.path.join(OUT, name)
        if image is not None and image.save(path):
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
        # The Scene Graph panel goes beside the viewer before any instance is located: the split
        # narrows the view, which moves every instance on screen.
        home = ancestor_of_class(v, "TabWidget")
        require(home is not None, "the scene view is in a pane")
        wide = v.width()
        split = app.getTabWidget(home.objectName()).splitHorizontally()
        require(split is not None, "split the viewer's pane")
        require(app.moveTab("sceneGraph", split), "move the Scene Graph panel beside the viewer")
        split = None
        ok = yield ("until", lambda: (graph_tree() is not None and graph_tree().isVisible() and view() is not None
                                      and view().width() < wide and scene_drawn()), POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel shows beside a narrower scene view")
        v = view()
        report("NOTE scene view %dx%d" % (v.width(), v.height()))
        key(v, Qt.Key_G, CTRL | SHIFT)
        key(v, Qt.Key_G, CTRL)
        key(v, Qt.Key_6, CTRL)
        key(v, Qt.Key_A)
        # Frame All is computed off the main thread and moves the camera whenever it lands; the
        # instance grid below is only valid under the camera every later probe sees.
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "Frame All is applied (%r)" % (v.property("natronSceneFreeCamera"),))
        yield ("sleep", SETTLE_MS)
        require(v.property("natronSceneDrawMode") == "unshaded",
                "Ctrl+6 draws unshaded (%r)" % v.property("natronSceneDrawMode"))

        section("tool bar")
        prims_button = level_button("sceneSelectPrims")
        instances_button = level_button("sceneSelectInstances")
        require(prims_button is not None and instances_button is not None, "the scene tool bar has the Prims and Instances buttons")
        check(prims_button.isCheckable() and instances_button.isCheckable(), "both buttons are checkable")
        check(prims_button.isChecked() and not instances_button.isChecked(), "Prims is checked at first")
        check(bool(prims_button.toolTip()) and bool(instances_button.toolTip()), "both buttons have tooltips")
        bar = tool_bar()
        top = bar.mapToGlobal(bar.rect().topLeft())
        bottom = bar.mapToGlobal(bar.rect().bottomRight())
        screen = QGuiApplication.primaryScreen().geometry()
        check(screen.contains(top) and screen.contains(bottom), "the scene tool bar fits on the %dx%d screen (%r to %r)"
              % (screen.width(), screen.height(), (top.x(), top.y()), (bottom.x(), bottom.y())))

        section("prims")
        centre = QPoint(v.width() // 2, v.height() // 2)
        check((yield from click(v, centre)) == [INSTANCER], "in Prims a click on the centre cube selects the instancer (got %r)" % (selection(),))

        section("instances")
        instances_button.click()
        QApplication.processEvents()
        check(level.getValue() == LEVEL_INSTANCES, "the Instances button sets the selection level preference (%r)" % level.getValue())
        check(instances_button.isChecked() and not prims_button.isChecked(), "Instances is checked")
        save_widget(tool_bar(), "m784-tool-bar.png")

        # Where each instance is drawn, by clicking a grid of points; no settings panel is open, so
        # nothing is written.
        framed = free_camera()
        sx = max(1, v.width() // GRID_COLUMNS)
        sy = max(1, v.height() // GRID_ROWS)
        hits = {}
        for row in range(GRID_ROWS):
            for column in range(GRID_COLUMNS):
                p = QPoint(sx // 2 + column * sx, sy // 2 + row * sy)
                picked = (yield from click(v, p))
                hits.setdefault(picked[0] if len(picked) == 1 else "", []).append(p)
            yield ("sleep", 0)
        report("NOTE grid hits: %r" % dict((k, len(p)) for k, p in hits.items()))
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok and free_camera() == framed, "the grid's clicks leave the camera where it was (%r, then %r)"
              % (framed, free_camera()))
        expected = ["%s<%d>" % (INSTANCER, i) for i in range(9)]
        check(sorted(k for k in hits if k) == sorted(expected), "the grid finds the nine instances and nothing else (%r)"
              % sorted(k for k in hits if k))
        require(all(e in hits for e in expected) and "" in hits, "every instance was found")
        centres = dict((i, centre_of(hits[expected[i]])) for i in range(9))
        check(centres[0].x() < centres[1].x() < centres[2].x() and centres[0].y() < centres[3].y() < centres[6].y(),
              "instance row * 3 + column runs left to right and top to bottom (%r)"
              % dict((i, (p.x(), p.y())) for i, p in centres.items()))
        empty = nearest(hits[""], QPoint(0, 0))
        check((yield from click(v, empty)) == [], "a click on empty space clears the selection (got %r)" % (selection(),))
        before = crop()
        check(all(red_at(before, centres[i]) for i in range(9)), "every instance is drawn before the prune")

        first = (yield from click(v, centres[PICKED[0]]))
        both = (yield from click(v, centres[PICKED[1]], SHIFT))
        check(both == sorted("%s<%d>" % (INSTANCER, i) for i in PICKED), "a click on instance %d and a Shift+click on "
              "instance %d select both (got %r, then %r)" % (PICKED[0], PICKED[1], first, both))

        def highlighted():
            image = crop()
            plain = mean_colour(image, centres[UNSELECTED])
            return all(colour_difference(mean_colour(image, centres[i]), plain) > HIGHLIGHT_DIFFERENCE for i in PICKED)
        ok = yield ("until", highlighted, POLL_TIMEOUT_S)
        image = crop()
        check(ok, "instances %r are drawn in the selection colour (%r) unlike instance %d (%r)"
              % (PICKED, [mean_colour(image, centres[i]) for i in PICKED], UNSELECTED, mean_colour(image, centres[UNSELECTED])))
        yield ("sleep", SETTLE_MS)
        save_view("m784-viewer-instance-highlight.png")
        check((yield from click(v, empty)) == [], "a click on empty space clears the instance selection (got %r)" % (selection(),))

        section("prune")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        prune = app.createNode("USDPrune", -1, None, props)
        require(prune is not None, "create USDPrune", plugin_problem("USDPrune"))
        nodes["prune"] = prune
        prune.setPosition(0, 150)
        pattern = prune.getParam("primPattern")
        mode = prune.getParam("mode")
        require(pattern is not None and mode is not None, "USDPrune has primPattern and mode parameters")
        mode.setValue(MODE_HIDE)
        require(prune.connectInput(0, usd), "connect the USDPrune to the USDRead")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, prune), "connect the Viewer to the USDPrune")
        ok = yield ("until", lambda: scene_drawn() and all(red_at(crop(), centres[i]) for i in range(9)), POLL_TIMEOUT_S)
        check(ok, "the view draws every instance through the USDPrune with an empty pattern")
        v = view()

        first = (yield from click(v, centres[PICKED[0]]))
        check(first == ["%s<%d>" % (INSTANCER, PICKED[0])], "a click on instance %d selects it (got %r)" % (PICKED[0], first))
        ok = yield ("until", lambda: pattern.getValue() == "%s<%d>" % (INSTANCER, PICKED[0]), POLL_TIMEOUT_S)
        check(ok, "the click writes %s<%d> into the Prim Pattern (%r)" % (INSTANCER, PICKED[0], pattern.getValue()))
        both = (yield from click(v, centres[PICKED[1]], SHIFT))
        check(both == sorted("%s<%d>" % (INSTANCER, i) for i in PICKED), "Shift+click on instance %d adds it (got %r)"
              % (PICKED[1], both))
        ok = yield ("until", lambda: pattern.getValue() == PATTERN, POLL_TIMEOUT_S)
        check(ok, "the Prim Pattern reads %s (%r)" % (PATTERN, pattern.getValue()))
        check(node_error(prune) == "", "USDPrune shows no error or warning (%r)" % node_error(prune))
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: knob_field_text(prune, "primPattern") == PATTERN, POLL_TIMEOUT_S)
        check(ok, "the Prim Pattern field of the USDPrune panel shows %s (%r)" % (PATTERN, knob_field_text(prune, "primPattern")))

        def pruned_drawn():
            image = crop()
            return (scene_drawn() and not any(red_at(image, centres[i]) for i in PICKED)
                    and all(red_at(image, centres[i]) for i in range(9) if i not in PICKED))
        ok = yield ("until", pruned_drawn, POLL_TIMEOUT_S)
        check(ok, "the view no longer draws instances %r and still draws the others" % (PICKED,))
        yield ("sleep", SETTLE_MS)
        save_view("m784-viewer-instance-selection.png")

        section("undo")
        check((yield from click(v, empty)) == [], "a click on empty space clears the selection (got %r)" % (selection(),))
        check(pattern.getValue() == PATTERN, "the click on empty space leaves the Prim Pattern %s (%r)" % (PATTERN, pattern.getValue()))
        undo()
        ok = yield ("until", lambda: pattern.getValue() == "%s<%d>" % (INSTANCER, PICKED[0]), POLL_TIMEOUT_S)
        check(ok, "Undo takes the Prim Pattern back to %s<%d> (%r)" % (INSTANCER, PICKED[0], pattern.getValue()))
        undo()
        ok = yield ("until", lambda: pattern.getValue() == "", POLL_TIMEOUT_S)
        check(ok, "a second Undo empties the Prim Pattern (%r)" % (pattern.getValue(),))
        ok = yield ("until", lambda: scene_drawn() and all(red_at(crop(), centres[i]) for i in range(9)), POLL_TIMEOUT_S)
        check(ok, "the view draws every instance again")
        v = view()
        yield from click(v, centres[PICKED[0]])
        both = (yield from click(v, centres[PICKED[1]], SHIFT))
        ok = yield ("until", lambda: pattern.getValue() == PATTERN, POLL_TIMEOUT_S)
        check(ok and both == sorted("%s<%d>" % (INSTANCER, i) for i in PICKED), "picking instances %r again writes %s (%r, %r)"
              % (PICKED, PATTERN, both, pattern.getValue()))
        ok = yield ("until", pruned_drawn, POLL_TIMEOUT_S)
        check(ok, "the view again no longer draws instances %r" % (PICKED,))

        section("scene graph")
        ok = yield ("until", lambda: graph_tree() is not None and graph_tree().isVisible() and find(INSTANCER).isValid(),
                    POLL_TIMEOUT_S)
        require(ok, "the Scene Graph panel lists %s" % INSTANCER)
        tree = graph_tree()
        tree.expand(find("/World"))
        tree.expand(find(INSTANCER))
        ok = yield ("until", lambda: instances_group().isValid(), POLL_TIMEOUT_S)
        require(ok, "%s has an Instances group" % INSTANCER)
        tree.expand(instances_group())
        ok = yield ("until", lambda: len(instance_labels()) == 9, POLL_TIMEOUT_S)
        check(ok, "the Instances group lists nine rows (%r)" % (instance_labels(),))
        check(instance_labels() == ["[%d] cube" % i for i in range(9)], "the rows read [i] cube (%r)" % (instance_labels(),))
        ok = yield ("until", lambda: selected_tree_paths() == sorted("%s<%d>" % (INSTANCER, i) for i in PICKED), POLL_TIMEOUT_S)
        check(ok, "the rows of the selected instances are selected (%r)" % (selected_tree_paths(),))
        yield ("sleep", SETTLE_MS)
        shot("m784-scene-graph-instances.png")

        section("scene graph row to viewer")
        row = rows(instances_group())
        require(len(row) == 9, "the Instances group still lists nine rows")
        tree = graph_tree()
        tree.selectionModel().select(row[ROW_PICKED], QItemSelectionModel.ClearAndSelect | QItemSelectionModel.Rows)
        QApplication.processEvents()
        wanted = "%s<%d>" % (INSTANCER, ROW_PICKED)
        ok = yield ("until", lambda: selection() == [wanted], POLL_TIMEOUT_S)
        check(ok, "selecting the row of instance %d selects %s in the viewer (%r)" % (ROW_PICKED, wanted, selection()))

        def row_highlighted():
            image = crop()
            return colour_difference(mean_colour(image, centres[ROW_PICKED]), mean_colour(image, centres[UNSELECTED])) > HIGHLIGHT_DIFFERENCE
        ok = yield ("until", row_highlighted, POLL_TIMEOUT_S)
        image = crop()
        check(ok, "instance %d is drawn in the selection colour (%r) unlike instance %d (%r)"
              % (ROW_PICKED, mean_colour(image, centres[ROW_PICKED]), UNSELECTED, mean_colour(image, centres[UNSELECTED])))
        check(pattern.getValue() == PATTERN, "selecting a row leaves the Prim Pattern %s (%r)" % (PATTERN, pattern.getValue()))

        level.setValue(original_level)
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        finish()
    except NameError:
        traceback.print_exc()
        os._exit(1)
