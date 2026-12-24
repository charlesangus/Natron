"""USDAssignPrototypes switching two picked instances of a point instancer to a new prototype,
checked on what the 3D viewer draws.

Graph: USDRead of a generated scene (/World/inst, a point instancer of nine red unit cubes on a 3x3
grid in the z = 0 plane, instance row * 3 + column, row 0 at the top; /World/ball, a green sphere at
the origin outside the instancer) into Viewer1; later a USDAssignPrototypes between them, its
settings open. Guides and the grid are hidden and the view draws unshaded, so a cube's red and a
sphere's green on screen say which prototype an instance draws.

Checks:
  - a click on instance 3 and a Shift+click on instance 7 with the node's settings open write
    /World/inst<3 7> into its Instances parameter;
  - with Replace With set to Primitives, Source First Input, Primitive Path /World/ball and Modify
    Source Primitive hiding it, the view draws instances 3 and 7 as green spheres, every other
    instance as a red cube, and nothing at the hidden ball;
  - the flattened output has /World/inst protoIndices 1 at 3 and 7 and 0 elsewhere, and two
    prototypes.

Mouse events are sent to the SceneViewport (synthesized window-system events do not reach Natron's
widgets under Xvfb). Run through Tests/gui/run-gui-test.sh. Screenshots and results.txt go to
$NATRON_GUI_TEST_OUT (default build/gui-test-out/). Exit status 0 only if every check passed.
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
TYPE_BY_INSTANCE = 1
REPLACE_PRIMITIVES = 1
MODIFY_HIDE = 1
INSTANCER = "/World/inst"
BALL = "/World/ball"
PICKED = [3, 7]
PATTERN = "/World/inst<3 7>"
SAMPLE_RADIUS = 3

try:
    import NatronEngine
    from pxr import Gf, Sdf, Usd, UsdGeom, Vt
    from PySide6.QtCore import QEvent, QPoint, QPointF, Qt
    from PySide6.QtGui import QGuiApplication, QMouseEvent
    from PySide6.QtTest import QTest
    from PySide6.QtWidgets import QAbstractButton, QApplication, QLabel, QLineEdit

    from guitest import (OUT, check, finish, node_error, plugin_problem, report, require, run, section, shot, viewer_up,
                         widgets_of)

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

    fixture_dir = os.path.realpath(os.path.join(OUT, "m790_assign_prototypes"))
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
    ball = UsdGeom.Sphere.Define(stage, BALL)
    ball.CreateRadiusAttr(0.6)
    ball.CreateDisplayColorAttr(Vt.Vec3fArray([Gf.Vec3f(0.05, 0.9, 0.05)]))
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
    viewer.setPosition(0, 450)

    # Kept for the whole run: a child wrapper dies with a temporary parent wrapper.
    _held = []

    def hold(w):
        if w is not None and not any(x is w for x in _held):
            _held.append(w)
        return w

    probe = app.createNode("USDWrite")
    require(probe is not None, "create the probe USDWrite", plugin_problem("USDWrite"))
    probe.getParam("exportMode").setValue(2)
    probe.setPosition(300, 300)
    probe_count = [0]

    def view():
        views = [w for w in widgets_of("SceneViewport") if w.isVisible()]
        return hold(views[0]) if views else None

    def scene_drawn():
        v = view()
        return (v is not None and bool(v.property("natronSceneSynced")) and bool(v.property("natronSceneShown"))
                and not v.property("natronSceneError"))

    def tool_bar():
        for w in QApplication.allWidgets():
            try:
                if w.objectName() == "sceneToolBar" and w.isVisible():
                    return hold(w)
            except RuntimeError:
                continue
        return None

    def selection():
        v = view()
        value = v.property("natronSceneSelection") if v is not None else None
        return sorted(str(p) for p in value) if value else []

    def mouse(v, kind, pos, button, buttons, modifiers=Qt.NoModifier):
        event = QMouseEvent(kind, QPointF(pos), QPointF(v.mapToGlobal(pos)), button, buttons, modifiers)
        QApplication.sendEvent(v, event)

    def free_camera():
        v = view()
        value = v.property("natronSceneFreeCamera") if v is not None else None
        return [round(float(x), 6) for x in value] if value else None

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

    def red(c):
        return c.red() > 150 and c.green() < 110 and c.blue() < 110

    def green(c):
        return c.green() > 150 and c.red() < 110 and c.blue() < 110

    def mostly(image, p, predicate):
        """Whether most pixels around p satisfy predicate."""
        if image is None:
            return False
        hits = 0
        total = 0
        for dy in range(-SAMPLE_RADIUS, SAMPLE_RADIUS + 1):
            for dx in range(-SAMPLE_RADIUS, SAMPLE_RADIUS + 1):
                x, y = p.x() + dx, p.y() + dy
                if 0 <= x < image.width() and 0 <= y < image.height():
                    total += 1
                    if predicate(image.pixelColor(x, y)):
                        hits += 1
        return total > 0 and hits * 2 > total

    def nearest(points, target):
        return min(points, key=lambda p: (p - target).manhattanLength())

    def centre_of(points):
        x = sum(p.x() for p in points) / float(len(points))
        y = sum(p.y() for p in points) / float(len(points))
        return nearest(points, QPoint(int(x), int(y)))

    def save_view(name):
        image = crop()
        path = os.path.join(OUT, name)
        if image is not None and image.save(path):
            report("SHOT " + path)
        else:
            check(False, "save the screenshot " + path)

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
        for w in panel.findChildren(QLineEdit):
            try:
                if w.isVisible() and tag in (w.toolTip() or ""):
                    return w.text()
            except RuntimeError:
                continue
        return None

    def read_stage(source):
        """Flattens source to a fresh .usda with the probe writer and opens it with pxr."""
        probe_count[0] += 1
        path = os.path.join(fixture_dir, "probe%d.usda" % probe_count[0])
        probe.disconnectInput(0)
        require(probe.connectInput(0, source), "connect the probe writer to %s" % source.getScriptName())
        probe.getParam("filename").setValue(path)
        if os.path.exists(path):
            os.remove(path)
        app.renderBlocking(probe, 1, 1)
        return Usd.Stage.Open(path) if os.path.isfile(path) else None

    def steps():
        require(viewer.connectInput(0, usd), "connect the Viewer to the USDRead")
        ok = yield ("until", lambda: viewer_up() or view() is not None, STARTUP_TIMEOUT_S)
        require(ok, "the viewer is up")
        ok = yield ("until", scene_drawn, STARTUP_TIMEOUT_S)
        v = view()
        require(ok, "the scene view shows the scene (%r)" % (v.property("natronSceneError") if v else None,))
        key(v, Qt.Key_G, CTRL | SHIFT)
        key(v, Qt.Key_G, CTRL)
        key(v, Qt.Key_6, CTRL)
        key(v, Qt.Key_A)
        # Frame All is computed off the main thread and moves the camera whenever it lands; the
        # instance positions below are only valid under the camera every later probe sees.
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        require(ok, "Frame All is applied (%r)" % (v.property("natronSceneFreeCamera"),))
        yield ("sleep", SETTLE_MS)
        require(v.property("natronSceneDrawMode") == "unshaded",
                "Ctrl+6 draws unshaded (%r)" % v.property("natronSceneDrawMode"))

        section("instance positions")
        prims_button = hold(tool_bar().findChild(QAbstractButton, "sceneSelectPrims")) if tool_bar() else None
        instances_button = hold(tool_bar().findChild(QAbstractButton, "sceneSelectInstances")) if tool_bar() else None
        require(prims_button is not None and instances_button is not None, "the scene tool bar has the Prims and Instances buttons")
        instances_button.click()
        QApplication.processEvents()
        check(level.getValue() == LEVEL_INSTANCES, "the Instances button sets the selection level preference (%r)" % level.getValue())

        # Where each instance is drawn, by clicking a grid of points; no settings panel is open, so
        # nothing is written.
        sx = max(1, v.width() // GRID_COLUMNS)
        sy = max(1, v.height() // GRID_ROWS)
        framed = free_camera()
        hits = {}
        for row in range(GRID_ROWS):
            for column in range(GRID_COLUMNS):
                p = QPoint(sx // 2 + column * sx, sy // 2 + row * sy)
                picked = yield from click(v, p)
                hits.setdefault(picked[0] if len(picked) == 1 else "", []).append(p)
            yield ("sleep", 0)
        ok = yield ("until", scene_drawn, POLL_TIMEOUT_S)
        check(ok and free_camera() == framed, "the grid's clicks leave the camera where it was (%r, then %r)"
              % (framed, free_camera()))
        expected = ["%s<%d>" % (INSTANCER, i) for i in range(9)]
        check(sorted(k for k in hits if k) == sorted(expected + [BALL]), "the grid finds the nine instances and the ball, nothing else (%r)"
              % sorted(k for k in hits if k))
        require(all(e in hits for e in expected) and "" in hits, "every instance was found")
        centres = dict((i, centre_of(hits[expected[i]])) for i in range(9))
        check(centres[0].x() < centres[1].x() < centres[2].x() and centres[0].y() < centres[3].y() < centres[6].y(),
              "instance row * 3 + column runs left to right and top to bottom (%r)"
              % dict((i, (p.x(), p.y())) for i, p in centres.items()))
        empty = nearest(hits[""], QPoint(0, 0))
        cleared = yield from click(v, empty)
        check(cleared == [], "a click on empty space clears the selection (got %r)" % (cleared,))
        ok = yield ("until", lambda: scene_drawn() and all(mostly(crop(), centres[i], red) for i in range(9)), POLL_TIMEOUT_S)
        check(ok, "every instance is drawn as a red cube before the node")

        section("pick")
        props = {"CreateNodeArgsPropSettingsOpened": NatronEngine.BoolNodeCreationProperty(True)}
        assign = app.createNode("USDAssignPrototypes", -1, None, props)
        require(assign is not None, "create USDAssignPrototypes", plugin_problem("USDAssignPrototypes"))
        assign.setPosition(0, 225)
        type_knob = assign.getParam("type")
        instances = assign.getParam("instances")
        replace_with = assign.getParam("replaceWith")
        primitive_path = assign.getParam("primitivePath")
        modify = assign.getParam("modifySourcePrimitive")
        require(all(k is not None for k in (type_knob, instances, replace_with, primitive_path, modify)),
                "USDAssignPrototypes has the type, instances, replaceWith, primitivePath and modifySourcePrimitive parameters")
        # The Instances parameter takes picks only while its Type needs it.
        type_knob.setValue(TYPE_BY_INSTANCE)
        require(assign.connectInput(0, usd), "connect the USDAssignPrototypes to the USDRead")
        viewer.disconnectInput(0)
        require(viewer.connectInput(0, assign), "connect the Viewer to the USDAssignPrototypes")
        ok = yield ("until", lambda: scene_drawn() and all(mostly(crop(), centres[i], red) for i in range(9)), POLL_TIMEOUT_S)
        check(ok, "with an empty selection the view draws every instance as a red cube")
        v = view()

        first = yield from click(v, centres[PICKED[0]])
        both = yield from click(v, centres[PICKED[1]], SHIFT)
        check(both == sorted("%s<%d>" % (INSTANCER, i) for i in PICKED), "a click on instance %d and a Shift+click on "
              "instance %d select both (got %r, then %r)" % (PICKED[0], PICKED[1], first, both))
        ok = yield ("until", lambda: instances.getValue() == PATTERN, POLL_TIMEOUT_S)
        check(ok, "the picks write %s into Instances (%r)" % (PATTERN, instances.getValue()))
        yield ("sleep", SETTLE_MS)
        ok = yield ("until", lambda: knob_field_text(assign, "instances") == PATTERN, POLL_TIMEOUT_S)
        check(ok, "the Instances field of the settings panel shows %s (%r)" % (PATTERN, knob_field_text(assign, "instances")))
        yield from click(v, empty)
        check(instances.getValue() == PATTERN, "a click on empty space leaves Instances %s (%r)" % (PATTERN, instances.getValue()))

        section("replace with a new prototype")
        replace_with.setValue(REPLACE_PRIMITIVES)
        primitive_path.setValue(BALL)
        modify.setValue(MODIFY_HIDE)

        def switched():
            image = crop()
            return (scene_drawn() and all(mostly(image, centres[i], green if i in PICKED else red) for i in range(9)))
        ok = yield ("until", switched, POLL_TIMEOUT_S)
        image = crop()
        shapes = dict((i, "green" if mostly(image, centres[i], green) else "red" if mostly(image, centres[i], red) else "other")
                      for i in range(9))
        check(ok, "instances %r are drawn as green spheres and every other instance as a red cube (%r)" % (PICKED, shapes))
        check(not any(mostly(image, centres[i], green) for i in range(9) if i not in PICKED),
              "no unpicked instance is drawn green")
        check(mostly(image, centres[4], red), "the hidden source sphere is not drawn over instance 4")
        check(node_error(assign) == "", "USDAssignPrototypes shows no error or warning (%r)" % node_error(assign))
        yield ("sleep", SETTLE_MS)
        save_view("m790_assign_prototypes.png")
        shot("m790_assign_prototypes_window.png")

        section("stage")
        flat = read_stage(assign)
        require(flat is not None, "the probe writer flattened the assigned scene")
        prim = flat.GetPrimAtPath(INSTANCER)
        require(bool(prim), "the flattened scene has %s" % INSTANCER)
        point_instancer = UsdGeom.PointInstancer(prim)
        indices = point_instancer.GetProtoIndicesAttr().Get()
        if indices is None:
            indices = point_instancer.GetProtoIndicesAttr().Get(1)
        wanted = [1 if i in PICKED else 0 for i in range(9)]
        check(indices is not None and list(indices) == wanted, "protoIndices is %r (got %r)" % (wanted, list(indices) if indices else indices))
        check(len(point_instancer.GetPrototypesRel().GetTargets()) == 2, "the instancer has two prototypes (%r)"
              % [str(t) for t in point_instancer.GetPrototypesRel().GetTargets()])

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
