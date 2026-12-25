"""USDModifyPointInstances Edit mode: picked instances moved, copied and pruned on the 3D view's
handle, recorded in the node's Recorded Edits and saved with the project.

Graph: USDRead of a generated scene (/World/inst, a point instancer of nine red unit cubes on a 3x3
grid in the z = 0 plane, 2.5 apart, instance row * 3 + column, row 0 at the top, ids 100 + index)
into Viewer1; later a USDModifyPointInstances between them, its settings open. A USDWrite probe
flattens the node's output to a .usda read back with pxr. The view is the front orthographic view
(Z), framed (A), unshaded with guides and the grid hidden.

Checks:
  - with the node's settings open and the Instances level on, picking instances 1, 4 and 7 shows
    the translate handle at their centre (natronSceneTransformFrame);
  - dragging its X arrow 2 units moves those three 2 along X in the node's output, and no other;
    Undo takes the move back in one step and Redo puts it back;
  - a Shift+drag of instance 0's X arrow records a copy: the output has a tenth instance, moved
    from instance 0, and Add Duplicates is on;
  - Delete on instance 8 hides it: its id is in the output's invisibleIds and Prune Method is
    Recorded Edits;
  - saved and reopened, the project's output still has the moves, the copy and the hidden instance.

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
GRID_COLUMNS = 32
GRID_ROWS = 20
VIEWER_NAVIGATION_PRESET = 0
LEVEL_PRIMS = 0
LEVEL_INSTANCES = 1
INSTANCER = "/World/inst"
SPACING = 2.5
FIRST_ID = 100
MOVED = [1, 4, 7]
COPIED = 0
HIDDEN = 8
MOVE_X = 2.0
COPY_X = -1.0
# The pixel scale comes from instance centres found on a click grid, a few pixels off.
MOVE_TOL = 0.3
TOL = 1e-4
TRANSLATE_X = 0
PRUNE_RECORDED_EDITS = 3
PROJECT_NAME = "m788_modify_point_instances.ntpz"

try:
    import NatronEngine
    import NatronGui
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QAbstractButton, QApplication, QMainWindow

    from guitest import OUT, check, class_name, menu_of, plugin_problem, report, require, run, section, viewer_up, widgets_of

    SHIFT, CTRL = Qt.ShiftModifier, Qt.ControlModifier

    settings = NatronEngine.natron.getSettings()
    navigation = settings.getParam("viewer3DNavigation")
    require(navigation is not None, "Preferences have a viewer3DNavigation parameter")
    level = settings.getParam("viewer3DSelectionLevel")
    require(level is not None, "Preferences have a viewer3DSelectionLevel parameter")
    original_navigation = navigation.getValue()
    original_level = level.getValue()
    navigation.setValue(VIEWER_NAVIGATION_PRESET)
    level.setValue(LEVEL_PRIMS)

    fixture_dir = os.path.realpath(os.path.join(OUT, "m788_modify_point_instances"))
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
    instancer.CreateIdsAttr(Vt.Int64Array([FIRST_ID + i for i in range(9)]))
    ORIGINAL = [(SPACING * (i % 3 - 1), SPACING * (1 - i // 3), 0.0) for i in range(9)]
    instancer.CreatePositionsAttr(Vt.Vec3fArray([Gf.Vec3f(*p) for p in ORIGINAL]))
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
    probe = app.createNode("USDWrite")
    require(probe is not None, "create the probe USDWrite", plugin_problem("USDWrite"))
    probe.getParam("exportMode").setValue(2)
    probe.setPosition(300, 300)
    probe_count = [0]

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
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def swapped():
        return int(prop("natronSceneSwappedFrames", 0) or 0)

    def drawn_since(frames):
        """The view shows its scene in a frame swapped after the count frames was read."""
        return scene_drawn() and swapped() > frames

    def tool_bar():
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "sceneToolBar" and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def selection():
        value = prop("natronSceneSelection")
        return sorted(str(p) for p in value) if value else []

    def handles():
        value = prop("natronSceneTransformHandles")
        return dict((int(h[0]), QPointF(float(h[1]), float(h[2]))) for h in value) if value else {}

    def frame_origin():
        value = prop("natronSceneTransformFrame")
        return [float(x) for x in value[:3]] if value and len(value) >= 3 else None

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(QPointF(pos))), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def deferred_clicks(v):
        return int(v.property("natronSceneDeferredClicks") or 0)

    def click(v, pos, modifiers=Qt.NoModifier):
        """Clicks pos and returns the selection once the click is picked: a click the stage could
        not pick at once waits in natronSceneDeferredClicks and selects later."""
        mouse(v, QEvent.MouseButtonPress, pos, Qt.LeftButton, Qt.LeftButton, modifiers)
        mouse(v, QEvent.MouseButtonRelease, pos, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        if deferred_clicks(v):
            ok = yield ("until", lambda: deferred_clicks(v) == 0, POLL_TIMEOUT_S)
            require(ok, "the click at (%d, %d) is picked within %ds" % (pos.x(), pos.y(), POLL_TIMEOUT_S))
        return selection()

    def drag(v, start, end, modifiers=Qt.NoModifier, count=10):
        mouse(v, QEvent.MouseButtonPress, start, Qt.LeftButton, Qt.LeftButton, modifiers)
        for i in range(1, count + 1):
            mouse(v, QEvent.MouseMove, start + (end - start) * (float(i) / count), Qt.NoButton, Qt.LeftButton, modifiers)
            QApplication.processEvents()
        mouse(v, QEvent.MouseButtonRelease, end, Qt.LeftButton, Qt.NoButton, modifiers)
        QApplication.processEvents()
        if deferred_clicks(v) or prop("natronSceneHandleEndOwed"):
            ok = yield ("until", lambda: deferred_clicks(v) == 0 and not prop("natronSceneHandleEndOwed"), POLL_TIMEOUT_S)
            require(ok, "the drag is replayed within %ds" % POLL_TIMEOUT_S)
        report("NOTE drag %.1f,%.1f to %.1f,%.1f; dragged handle %r"
               % (start.x(), start.y(), end.x(), end.y(), prop("natronSceneDraggedHandle")))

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

    def save_view(name):
        image = crop()
        path = os.path.join(OUT, name)
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

    def nearest(points, target):
        return min(points, key=lambda p: (p - target).manhattanLength())

    def centre_of(points):
        x = sum(p.x() for p in points) / float(len(points))
        y = sum(p.y() for p in points) / float(len(points))
        return nearest(points, QPoint(int(x), int(y)))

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

    def trigger(prefix):
        a = edit_menu_action(prefix)
        if not check(a is not None and a.isEnabled(), "an enabled %s action is in the Edit menu" % prefix.title()):
            return False
        a.trigger()
        QApplication.processEvents()
        return True

    def read_output(host, writer, source):
        """The positions and invisibleIds of the instancer in source's output, flattened by writer."""
        probe_count[0] += 1
        path = os.path.join(fixture_dir, "probe%d.usda" % probe_count[0])
        writer.disconnectInput(0)
        require(writer.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        writer.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        host.renderBlocking(writer, 1, 1)
        out = Usd.Stage.Open(path) if os.path.isfile(path) else None
        require(out is not None, "the probe writes %s" % path)
        prim = UsdGeom.PointInstancer(out.GetPrimAtPath(INSTANCER))
        require(bool(prim), "the output has %s" % INSTANCER)
        time = Usd.TimeCode(1)
        positions = [tuple(float(c) for c in p) for p in (prim.GetPositionsAttr().Get(time) or [])]
        invisible = sorted(int(i) for i in (prim.GetInvisibleIdsAttr().Get(time) or []))
        return positions, invisible

    def recorded_dx(text):
        """The X translate of the first row of Recorded Edits, whose last three fields are its translate."""
        fields = text.split(";")[0].split()
        return float(fields[-3]) if len(fields) >= 3 else 0.0

    def near(a, b, tol):
        return all(abs(x - y) <= tol for x, y in zip(a, b))

    def moved_as_expected(positions, dx):
        """Whether MOVED are dx along X from where they were and the other instances are not."""
        if len(positions) < 9:
            return False
        for i in range(9):
            want = (ORIGINAL[i][0] + (dx if i in MOVED else 0.0), ORIGINAL[i][1], ORIGINAL[i][2])
            if not near(positions[i], want, MOVE_TOL if i in MOVED else TOL):
                return False
        steps = [positions[i][0] - ORIGINAL[i][0] for i in MOVED]
        return max(steps) - min(steps) <= TOL

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        require(ok, "the scene view shows the scene (%r)" % (prop("natronSceneError"),))
        v = view()
        key(v, Qt.Key_G, CTRL | SHIFT)
        key(v, Qt.Key_G, CTRL)
        key(v, Qt.Key_6, CTRL)
        key(v, Qt.Key_Z)
        ok = yield ("until", lambda: prop("natronSceneViewMode") == "front", POLL_TIMEOUT_S)
        require(ok, "Z shows the front view (%r)" % (prop("natronSceneViewMode"),))
        frames = swapped()
        key(v, Qt.Key_A)
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        require(ok, "Frame All is applied")

        section("instance positions")
        bar = tool_bar()
        instances_button = hold(bar.findChild(QAbstractButton, "sceneSelectInstances")) if bar is not None else None
        require(instances_button is not None, "the scene tool bar has the Instances button")
        instances_button.click()
        QApplication.processEvents()
        require(level.getValue() == LEVEL_INSTANCES, "the Instances button sets the selection level (%r)" % level.getValue())
        # Where each instance is drawn, by clicking a grid of points with no settings panel open.
        sx = max(1, v.width() // GRID_COLUMNS)
        sy = max(1, v.height() // GRID_ROWS)
        hits = {}
        for row in range(GRID_ROWS):
            for column in range(GRID_COLUMNS):
                p = QPoint(sx // 2 + column * sx, sy // 2 + row * sy)
                picked = yield from click(v, p)
                hits.setdefault(picked[0] if len(picked) == 1 else "", []).append(p)
            yield ("sleep", 0)
        expected = ["%s<%d>" % (INSTANCER, i) for i in range(9)]
        require(all(e in hits for e in expected) and "" in hits, "the grid finds every instance (%r)" % sorted(k for k in hits if k))
        centres = dict((i, centre_of(hits[expected[i]])) for i in range(9))
        pixels_per_unit = (centres[2].x() - centres[0].x()) / (2.0 * SPACING)
        require(pixels_per_unit > 1.0, "instances run left to right (%r)" % dict((i, (p.x(), p.y())) for i, p in centres.items()))
        report("NOTE %.2f pixels per unit" % pixels_per_unit)
        empty = nearest(hits[""], QPoint(0, 0))
        check((yield from click(v, empty)) == [], "a click on empty space clears the selection")

        section("edit mode")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        modify = app.createNode("USDModifyPointInstances", -1, None, props)
        require(modify is not None, "create USDModifyPointInstances", plugin_problem("USDModifyPointInstances"))
        modify.setPosition(0, 150)
        recorded = modify.getParam("recordedEdits")
        add_duplicates = modify.getParam("addDuplicates")
        prune_method = modify.getParam("pruneMethod")
        require(all(k is not None for k in (recorded, add_duplicates, prune_method)),
                "USDModifyPointInstances has the recordedEdits, addDuplicates and pruneMethod parameters")
        require(modify.connectInput(0, usd), "connect the USDModifyPointInstances to the USDRead")
        frames = swapped()
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, modify), "connect the Viewer to the USDModifyPointInstances")
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        require(ok, "the view shows the node's output")
        v = view()
        key(v, Qt.Key_T)
        ok = yield ("until", lambda: prop("natronSceneTransformTool") == "translate", POLL_TIMEOUT_S)
        check(ok, "T picks the Translate tool (%r)" % (prop("natronSceneTransformTool"),))

        yield from click(v, centres[MOVED[0]])
        for i in MOVED[1:]:
            yield from click(v, centres[i], SHIFT)
        wanted = sorted("%s<%d>" % (INSTANCER, i) for i in MOVED)
        check(selection() == wanted, "clicks pick instances %r (%r)" % (MOVED, selection()))
        ok = yield ("until", lambda: TRANSLATE_X in handles(), POLL_TIMEOUT_S)
        require(ok, "the picked instances get the translate handle (%r)" % sorted(handles()))
        centre = [sum(ORIGINAL[i][c] for i in MOVED) / len(MOVED) for c in range(3)]
        # The handles are published by a paint, so until the paint after the last click they
        # still stand where the first picks put them.
        ok = yield ("until", lambda: TRANSLATE_X in handles() and frame_origin() is not None
                    and near(frame_origin(), centre, 1e-3), POLL_TIMEOUT_S)
        check(ok, "the handle stands at the picked instances' centre %r (%r)" % (centre, frame_origin()))

        section("move")
        start = handles()[TRANSLATE_X]
        yield from drag(v, start, start + QPointF(MOVE_X * pixels_per_unit, 0.0))
        ok = yield ("until", lambda: bool(recorded.getValue()), POLL_TIMEOUT_S)
        check(ok, "the drag writes Recorded Edits (%r)" % (recorded.getValue(),))
        report("NOTE recorded edits %r" % (recorded.getValue(),))
        # An edit made while the node renders applies when that render ends, so the output (and the
        # handle drawn from it) shows the recorded delta only after that.
        moved_centre = [centre[0] + recorded_dx(recorded.getValue()), centre[1], centre[2]]
        ok = yield ("until", lambda: scene_drawn() and frame_origin() is not None
                    and near(frame_origin(), moved_centre, 1e-3), POLL_TIMEOUT_S)
        check(ok, "the handle follows the recorded move to %r (%r)" % (moved_centre, frame_origin()))
        positions, invisible = read_output(app, probe, modify)
        check(moved_as_expected(positions, MOVE_X), "instances %r move %g along X and the others stay (%r)" % (MOVED, MOVE_X, positions))
        after_move = recorded.getValue()

        trigger("undo")
        ok = yield ("until", lambda: recorded.getValue() == "", POLL_TIMEOUT_S)
        check(ok, "one Undo takes the whole drag back (%r)" % (recorded.getValue(),))
        frames = swapped()
        trigger("redo")
        ok = yield ("until", lambda: recorded.getValue() == after_move, POLL_TIMEOUT_S)
        check(ok, "Redo puts the move back (%r)" % (recorded.getValue(),))
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        check(ok, "the view redraws after Redo")

        section("copy")
        check((yield from click(v, empty)) == [], "a click on empty space clears the selection")
        picked = yield from click(v, centres[COPIED])
        check(picked == ["%s<%d>" % (INSTANCER, COPIED)], "a click picks instance %d (%r)" % (COPIED, picked))
        ok = yield ("until", lambda: TRANSLATE_X in handles() and frame_origin() is not None
                    and near(frame_origin(), ORIGINAL[COPIED], 1e-3), POLL_TIMEOUT_S)
        require(ok, "the handle moves to instance %d (%r)" % (COPIED, frame_origin()))
        start = handles()[TRANSLATE_X]
        yield from drag(v, start, start + QPointF(COPY_X * pixels_per_unit, 0.0), SHIFT)
        ok = yield ("until", lambda: bool(add_duplicates.getValue()), POLL_TIMEOUT_S)
        check(ok, "a Shift+drag turns Add Duplicates on")
        positions, invisible = read_output(app, probe, modify)
        check(len(positions) == 10, "a Shift+drag adds a tenth instance (%d)" % len(positions))
        if len(positions) == 10:
            copy_at = (ORIGINAL[COPIED][0] + COPY_X, ORIGINAL[COPIED][1], ORIGINAL[COPIED][2])
            check(near(positions[9], copy_at, MOVE_TOL), "the copy is at %r (%r)" % (copy_at, positions[9]))
            check(near(positions[COPIED], ORIGINAL[COPIED], TOL), "instance %d stays (%r)" % (COPIED, positions[COPIED]))
        check(moved_as_expected(positions, MOVE_X), "the earlier move is kept")

        section("prune")
        check((yield from click(v, empty)) == [], "a click on empty space clears the selection")
        picked = yield from click(v, centres[HIDDEN])
        check(picked == ["%s<%d>" % (INSTANCER, HIDDEN)], "a click picks instance %d (%r)" % (HIDDEN, picked))
        frames = swapped()
        key(v, Qt.Key_Delete)
        ok = yield ("until", lambda: prune_method.getValue() == PRUNE_RECORDED_EDITS, POLL_TIMEOUT_S)
        check(ok, "Delete sets Prune Method to Recorded Edits (%r)" % (prune_method.getValue(),))
        positions, invisible = read_output(app, probe, modify)
        check(invisible == [FIRST_ID + HIDDEN], "Delete hides instance %d (invisibleIds %r)" % (HIDDEN, invisible))
        check(len(positions) == 10, "hiding keeps every instance (%d)" % len(positions))
        ok = yield ("until", lambda: drawn_since(frames), POLL_TIMEOUT_S)
        check(ok, "the view redraws after the prune")
        save_view("m788-viewer-modified-instances.png")

        section("save and reopen")
        modify_name = modify.getScriptName()
        probe_name = probe.getScriptName()
        path = os.path.join(fixture_dir, PROJECT_NAME)
        if os.path.exists(path):
            os.remove(path)
        require(app.saveProjectAs(path), "save the project to " + path)
        require(app.resetProject(), "reset the project")
        ok = yield ("until", lambda: app.getNode(modify_name) is None and app.getNode(probe_name) is None, POLL_TIMEOUT_S)
        require(ok, "resetting the project removes its nodes")
        reloaded = app.loadProject(path)
        require(reloaded is not None, "reopen " + path)
        ok = yield ("until", lambda: reloaded.getNode(modify_name) is not None and reloaded.getNode(probe_name) is not None,
                    POLL_TIMEOUT_S)
        require(ok, "the nodes are back after reopening")
        back = reloaded.getNode(modify_name)
        ok = yield ("until", lambda: back.getParam("recordedEdits").getValue() != "", POLL_TIMEOUT_S)
        check(ok, "the Recorded Edits are saved")
        reloaded_gui = NatronGui.natron.getGuiInstance(reloaded.getAppID())
        positions, invisible = read_output(reloaded_gui, reloaded.getNode(probe_name), back)
        check(len(positions) == 10 and moved_as_expected(positions, MOVE_X),
              "reopened, the moves and the copy are kept (%r)" % (positions,))
        check(invisible == [FIRST_ID + HIDDEN], "reopened, instance %d stays hidden (%r)" % (HIDDEN, invisible))

        level.setValue(original_level)
        navigation.setValue(original_navigation)

    run(steps())
except Exception:
    try:
        check(False, "setup error: " + traceback.format_exc())
        from guitest import finish
        finish()
    except Exception:
        traceback.print_exc()
        os._exit(1)
